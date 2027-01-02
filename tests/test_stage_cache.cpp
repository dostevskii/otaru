// test_stage_cache: the stage cache K1/K2 (P5-R5) with the exposure gain folded into to_log (P5-R4). One Pipeline
// renders input A (the bitexact scene, 1024x683, original pixel size) while the settings change one at a time; every
// render must equal, bit for bit, a fresh Pipeline's render of the same input and settings. The GPU profile shows the
// path: full (expose and develop scopes), K1 (develop only: to_log from the cached linear expose result) or K2
// (neither: print_expose, or scan for scan_film, from the cached cmy_film). configure() for a setting that the
// research's table 6.2 lists without CPU work and as a push or per-render constant records no GPU work. The exception
// in that table is grain_uniformity_offset (StochasticDigest::uniformity): it lives in the grain table, which configure() uploads (step 22, grain_uniformity_offset_change).
// Plan 15 task 4 (P15-R7): the light leak and the date stamp (and its text, set_stamp_text) are in K1's key; an exposure
// change with the leak on still goes from K1 (with the date on it restarts: the date does not follow the exposure). The light's table is uploaded by the render when it changes (one more submit).
// Oracle-free.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/mask.hpp"
#include "engine/mask_planes.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace otaru;

constexpr int kW = 1024, kH = 683;
constexpr double kPx = 8.223684210526315;   // original pixel size (35 mm over 4256 px)
constexpr double kAe = 0.4;                 // the photo's stored AE (settings ae_ev), used once auto_exposure is on

enum class Path { Full, K1, K2 };
const char* name(Path p) { return p == Path::Full ? "full" : p == Path::K1 ? "K1" : "K2"; }

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<float> a = scene(kW, kH);
            std::vector<float> b = a;   // another input of the same size
            for (float& v : b) v *= 0.5f;
            std::vector<float> out(a.size());

            double px = kPx;   // render_gpu's pixel size (a K1 key field)
            OutputGamut gamut = OutputGamut::Oklch;   // set on both pipelines (not a RenderSettings field)
            std::string stamp;                        // set_stamp_text on both pipelines
            const auto fresh = [&](const RenderSettings& s, const std::vector<float>& in) {
                Pipeline p(ctx, baked);
                p.set_output_gamut(gamut);
                p.set_stamp_text(stamp);
                p.configure(s);
                p.set_input(in, kW, kH);
                p.render_gpu(px);
                p.read_output(out);
                return fnv1a64(out);
            };

            Pipeline pipe(ctx, baked);
            RenderSettings s;
            s.auto_exposure = false;
            s.ae_ev = kAe;
            const std::vector<float>* input = &a;
            pipe.set_input(a, kW, kH);
            ctx.set_profiling(true);
            int step = 0;
            // none: the change is a push-constant / per-render one, so configure() must record no GPU work
            const auto run = [&](const char* what, const std::function<void(RenderSettings&)>& edit, Path want,
                                 bool none) -> uint64_t {
                ++step;
                edit(s);
                ctx.take_profile();
                pipe.set_stamp_text(stamp);
                const gpu::Counters c0 = ctx.counters();
                pipe.configure(s);
                const gpu::Counters c1 = ctx.counters();
                const bool gpu_work = c1.copies != c0.copies || c1.dispatches != c0.dispatches || c1.submits != c0.submits;
                ctx.take_profile();
                pipe.render_gpu(px);
                const uint64_t submits = ctx.counters().submits - c1.submits;
                bool expose = false, develop = false, mist_build = false, light_upload = false;
                for (const auto& r : ctx.take_profile()) {
                    expose = expose || r.label.starts_with("expose/");
                    develop = develop || r.label.starts_with("develop/");
                    mist_build = mist_build || r.label.find("fft_kernel") != std::string::npos;
                    light_upload = light_upload || r.label == "film_light/copy";
                }
                // P5-R2: one submit; the boost reads its maximum back, a mist kernel build (Mist::build) flushes too, and so
                // does a changed light table (P15-R7)
                // (P23b-R4: each full-size mist is its own submit too)
                const uint64_t mists = uint64_t(s.mist.active) + uint64_t(s.enlarger_mist.active);
                CHECK(kMac || mist_build || submits == 1 ||   // a profiled Mac submits every command
                      (submits <= 1 + mists + uint64_t(s.boost_ev != 0 || light_upload) && submits >= 2));
                pipe.read_output(out);
                const uint64_t got = fnv1a64(out);
                const uint64_t ref = fresh(s, *input);
                const Path path = expose ? Path::Full : develop ? Path::K1 : Path::K2;
                std::printf("step %2d %-24s path %-4s (want %-4s) configure GPU work %d  hash %016llx fresh %016llx\n", step,
                            what, name(path), name(want), int(gpu_work), static_cast<unsigned long long>(got),
                            static_cast<unsigned long long>(ref));
                CHECK(got == ref);
                CHECK(path == want);
                if (want == Path::Full) CHECK(develop);   // a full render has both scopes
                if (none) CHECK(!gpu_work);
                return got;
            };
            const auto keep = [](RenderSettings&) {};
            const uint64_t none1 = run("default", keep, Path::Full, false);
            {   // cache_fresh_filter (P13-R4): the camera filter is in K1's key and the shared tc_lut's key: none, hoya_r1,
                // none again; each equals a fresh Pipeline (run checks that) and the third is the first, bit for bit
                const uint64_t red =
                    run("camera_filter hoya_r1", [](RenderSettings& r) { r.camera_filter = "hoya_r1"; }, Path::Full, false);
                CHECK(red != none1);
                CHECK(run("camera_filter none", [](RenderSettings& r) { r.camera_filter = "none"; }, Path::Full, false) ==
                      none1);
            }
            run("exposure_ev +0.7", [](RenderSettings& r) { r.exposure_ev = 0.7; }, Path::K1, true);
            run("auto_exposure on", [](RenderSettings& r) { r.auto_exposure = true; }, Path::K1, true);
            // ae_from_settings (P11-R8): the gain reads settings.ae_ev, a push constant like exposure_ev
            run("ae_ev 0.7", [](RenderSettings& r) { r.ae_ev = 0.7; }, Path::K1, true);
            run("ae_ev 0.2", [](RenderSettings& r) { r.ae_ev = 0.2; }, Path::K1, true);
            run("ae_ev back", [](RenderSettings& r) { r.ae_ev = kAe; }, Path::K1, true);
            run("print_exposure 1.2", [](RenderSettings& r) { r.print_exposure = 1.2; }, Path::K2, true);
            run("y_filter_shift 5", [](RenderSettings& r) { r.y_filter_shift = 5; }, Path::K2, false);
            run("glare_percent 0.05", [](RenderSettings& r) { r.glare_percent = 0.05; }, Path::K2, true);
            run("unsharp_amount 0.3", [](RenderSettings& r) { r.unsharp_amount = 0.3; }, Path::K2, true);
            run("halation_amount 0.5", [](RenderSettings& r) { r.halation_amount = 0.5; }, Path::Full, true);
            // an inactive mist's other fields are not in K1
            run("mist_strength 0.8, off", [](RenderSettings& r) { r.mist.strength = 0.8; }, Path::K2, true);
            run("mist_active", [](RenderSettings& r) { r.mist.active = true; }, Path::Full, true);
            run("grain_seed 7", [](RenderSettings& r) { r.grain_seed = 7; }, Path::K1, true);
            run("boost_ev 1", [](RenderSettings& r) { r.boost_ev = 1; }, Path::Full, true);
            // the boost keeps the gain in the expose matrix: an exposure change runs everything
            run("exposure_ev 0.9, boost on", [](RenderSettings& r) { r.exposure_ev = 0.9; }, Path::Full, true);
            run("boost_ev 0", [](RenderSettings& r) { r.boost_ev = 0; }, Path::K1, true);   // K1 of step 9 again
            run("auto_exposure off", [](RenderSettings& r) { r.auto_exposure = false; }, Path::K1, true);
            {   // with auto_exposure off the stored ae_ev is not used: ae_ev 0.7 gives ae_ev 0's bits (and K2's gain)
                const uint64_t zero = run("ae_ev 0, ae off", [](RenderSettings& r) { r.ae_ev = 0; }, Path::K2, true);
                CHECK(run("ae_ev 0.7, ae off", [](RenderSettings& r) { r.ae_ev = 0.7; }, Path::K2, true) == zero);
                run("ae_ev back, ae off", [](RenderSettings& r) { r.ae_ev = kAe; }, Path::K2, true);
            }
            {   // dir_amount_change (P11-R10; plan 10 hand-over: the K2 amount row): the amount is in K2's key, develop
                // runs again from K1; back to 1 gives the render before it, bit for bit
                const uint64_t before = run("before dir amount", keep, Path::K2, true);
                const uint64_t half =
                    run("dir_amount 0.5", [](RenderSettings& r) { r.dir_couplers_amount = 0.5; }, Path::K1, false);
                CHECK(half != before);
                CHECK(run("dir_amount back to 1", [](RenderSettings& r) { r.dir_couplers_amount = 1; }, Path::K1,
                          false) == before);
                // P11-R23: each other DIR value alone (one after another) is in K2's key: develop again from K1, equal
                // to a new Pipeline's render; an amount past the fold (1.5) too; all back gives the render before.
                using Edit = std::function<void(RenderSettings&)>;
                const std::pair<const char*, Edit> dir_edits[] = {
                    {"dir_amount 1.5 (folded)", [](RenderSettings& r) { r.dir_couplers_amount = 1.5; }},
                    {"dir_inhibition_same 0.8", [](RenderSettings& r) { r.dir_inhibition_samelayer = 0.8; }},
                    {"dir_inhibition_inter 1.4", [](RenderSettings& r) { r.dir_inhibition_interlayer = 1.4; }},
                    {"dir_gamma_same_r 0.4", [](RenderSettings& r) { r.dir_gamma_samelayer_r = 0.4; }},
                    {"dir_gamma_g_to_b 0.3", [](RenderSettings& r) { r.dir_gamma_g_to_b = 0.3; }},
                    {"dir_donor_k_g 0.5", [](RenderSettings& r) { r.dir_langmuir_donor_k_g = 0.5; }},
                    {"dir_receiver_k_b 0.5", [](RenderSettings& r) { r.dir_langmuir_receiver_k_b = 0.5; }},
                    {"dir_diffusion 40", [](RenderSettings& r) { r.dir_diffusion_size_um = 40; }},
                    {"dir_tail 100", [](RenderSettings& r) { r.dir_diffusion_tail_um = 100; }},
                    {"dir_tail_weight 0.2", [](RenderSettings& r) { r.dir_diffusion_tail_weight = 0.2; }},
                    {"dir_active off", [](RenderSettings& r) { r.dir_couplers_active = false; }},
                };
                for (const auto& [what, edit] : dir_edits) run(what, edit, Path::K1, false);
                CHECK(run("dir all back", [](RenderSettings& r) {
                          const RenderSettings d;
                          r.dir_couplers_active = d.dir_couplers_active;
                          r.dir_couplers_amount = d.dir_couplers_amount;
                          r.dir_inhibition_samelayer = d.dir_inhibition_samelayer;
                          r.dir_inhibition_interlayer = d.dir_inhibition_interlayer;
                          reset_dir_gammas(r);
                          r.dir_langmuir_donor_k_g = d.dir_langmuir_donor_k_g;
                          r.dir_langmuir_receiver_k_b = d.dir_langmuir_receiver_k_b;
                          r.dir_diffusion_size_um = d.dir_diffusion_size_um;
                          r.dir_diffusion_tail_um = d.dir_diffusion_tail_um;
                          r.dir_diffusion_tail_weight = d.dir_diffusion_tail_weight;
                      }, Path::K1, false) == before);
            }
            // plan 11 (P11-R3, P11-R4): the Scene Curve is in K1's key and, while on, puts the gain before the film (no
            // K1 restart); the Tone Curve is after K2. The configure of a new curve uploads its table.
            CurveSet s_curve;
            for (const CurveChannel c : kCurveChannels) s_curve[c].points = {{0, 0}, {0.25, 0.18}, {0.75, 0.82}, {1, 1}};
            run("scene_curve_change", [&](RenderSettings& r) { r.scene_curve = s_curve; }, Path::Full, false);
            run("scene_curve_then_exposure", [](RenderSettings& r) { r.exposure_ev = 0.4; }, Path::Full, true);
            // another shape at the same gain
            run("scene_curve_change_again", [](RenderSettings& r) { r.scene_curve.luma.points = {{0, 0.05}, {1, 1}}; },
                Path::Full, false);
            run("scene_curve identity", [](RenderSettings& r) { r.scene_curve = {}; }, Path::K1, true);   // K1 kept
            run("tone_curve_change", [&](RenderSettings& r) { r.tone_curve = s_curve; }, Path::K2, false);
            // plan 12 (P12-R3): the edit layer is after K2 like the Tone Curve; its uniforms upload at configure. A
            // contrast change reruns only print_expose onward, an exposure change after it still matches a fresh render.
            run("edit_change contrast", [](RenderSettings& r) { r.edit.contrast = 30; }, Path::K2, false);
            run("edit_then_exposure", [](RenderSettings& r) { r.exposure_ev = 0.45; }, Path::K1, true);
            run("edit_change more", [](RenderSettings& r) { r.edit.saturation = -40; r.edit.vibrance = 25; }, Path::K2, false);
            run("edit identity", [](RenderSettings& r) { r.edit = {}; }, Path::K2, true);
            // plan 15 task 4 (P15-R7): the light before the film; configure records no GPU work for it
            run("leak on", [](RenderSettings& r) { r.marks.leak = {true, "auto", 1.0, 1.0, 9}; }, Path::Full, true);
            run("leak then exposure", [](RenderSettings& r) { r.exposure_ev = 0.3; }, Path::K1, true);
            run("leak amount 2", [](RenderSettings& r) { r.marks.leak.amount = 2; }, Path::Full, true);
            run("stamp on, no text", [](RenderSettings& r) { r.marks.stamp.active = true; }, Path::K2, true);
            run("stamp text", [&](RenderSettings&) { stamp = "'26 11 29"; }, Path::Full, true);
            run("stamp then exposure", [](RenderSettings& r) { r.exposure_ev = 0.45; }, Path::Full, true);   // the date does not follow the exposure
            run("stamp text again", keep, Path::K2, true);
            run("marks off", [](RenderSettings& r) { r.marks = {}; }, Path::Full, true);
            // plan 10's inputs (plan 10 final review, Important 1); the Tone Curve stays on from here
            run("grain_rms_scale_change", [](RenderSettings& r) { r.grain_rms_scale = 1.5; }, Path::K1, true);
            run("grain_uniformity_offset_change", [](RenderSettings& r) { r.grain_uniformity_offset = 0.2; }, Path::K1,
                false);   // configure uploads the grain table
            run("output_space_p3", [](RenderSettings& r) { r.output_space = "Display P3"; }, Path::K2, false);
            run("output_gamut_cam16", [&](RenderSettings&) {
                    gamut = OutputGamut::Cam16Classic;
                    pipe.set_output_gamut(gamut);
                }, Path::K2, true);
            run("film kodak_gold_200", [](RenderSettings& r) { r.film = "kodak_gold_200"; }, Path::Full, false);
            input = &b;   // same size, other data: the caches must not survive it
            pipe.set_input(b, kW, kH);
            run("new input", keep, Path::Full, true);
            run("exposure_ev -0.3", [](RenderSettings& r) { r.exposure_ev = -0.3; }, Path::K1, true);
            run("configure again", keep, Path::K2, true);   // same settings: same result from K2
            run("velvia_100 scan_film", [](RenderSettings& r) { r.film = "fujifilm_velvia_100"; r.scan_film = true; },
                Path::Full, false);
            run("unsharp_amount 0.5 (scan_film)", [](RenderSettings& r) { r.unsharp_amount = 0.5; }, Path::K2, true);
            {   // Task 6b review: a positive film's receiver Langmuir k is in K2's key (develop again from K1)
                const uint64_t before = run("before receiver k", keep, Path::K2, true);
                CHECK(run("dir_receiver_k_g 0.5 (velvia)", [](RenderSettings& r) { r.dir_langmuir_receiver_k_g = 0.5; },
                          Path::K1, false) != before);
                CHECK(run("dir_receiver_k_g back", [](RenderSettings& r) { r.dir_langmuir_receiver_k_g = 1; }, Path::K1,
                          false) == before);
            }
            px = 2 * kPx;
            run("pixel size x2", keep, Path::Full, true);
            // plan 13 (P13-R3): the film's development time is in K2's key (develop again from K1), the same time is a K2
            // hit; the print's time is after K2 (configure uploads the print tables)
            run("film kodak_doublex", [](RenderSettings& r) {
                    r.film = "kodak_doublex";
                    r.print = "kodak_2302";
                    r.scan_film = false;
                }, Path::Full, false);
            run("film_development_time 12", [](RenderSettings& r) { r.film_development_time = 12; }, Path::K1, false);
            run("film_development_time 12 again", keep, Path::K2, true);
            run("film_development_time 4", [](RenderSettings& r) { r.film_development_time = 4; }, Path::K1, false);
            run("print_development_time 2", [](RenderSettings& r) { r.print_development_time = 2; }, Path::K2, false);
            {   // km (plan 23 task 2, P23-R1): KM, the camera mist's result on drag frames (set_drag_lite). Its own Pipeline q with
                // bpm05 on; every render equals a fresh Pipeline's (drag lite as q's) bit for bit; "expose/mist" in the profile
                // says whether the camera mist ran (a KM hit copies KM and goes on at the lens blur).
                const Vec2 xy{0.3457, 0.3585};   // the as-shot light (wb_custom needs one)
                double qpx = kPx;
                const std::vector<float>* qin = &a;
                const auto fresh_q = [&](const RenderSettings& r, bool lite) {
                    Pipeline p(ctx, baked);
                    p.configure(r);
                    p.set_input(*qin, kW, kH, xy);
                    p.set_drag_lite(lite);
                    p.render_gpu(qpx);
                    p.read_output(out);
                    return fnv1a64(out);
                };
                RenderSettings m;
                m.auto_exposure = false;
                m.mist = {true, "black_pro_mist", 0.5};
                Pipeline q(ctx, baked);
                q.set_input(a, kW, kH, xy);
                const auto km = [&](const char* what, const std::function<void(RenderSettings&)>& edit, bool want_mist,
                                    bool lite = true) {
                    edit(m);
                    q.configure(m);
                    q.set_drag_lite(lite);
                    ctx.take_profile();
                    const uint64_t s0 = ctx.counters().submits;
                    q.render_gpu(qpx);
                    const uint64_t submits = ctx.counters().submits - s0;
                    bool expose = false, mist = false;
                    for (const auto& r : ctx.take_profile()) {
                        expose = expose || r.label.starts_with("expose/");
                        mist = mist || r.label.starts_with("expose/mist");
                    }
                    q.read_output(out);
                    const uint64_t got = fnv1a64(out);
                    const uint64_t ref = fresh_q(m, lite);
                    std::printf("%-26s expose %d mist %d (want %d) submits %llu hash %016llx fresh %016llx\n", what, int(expose),
                                int(mist), int(want_mist), static_cast<unsigned long long>(submits),
                                static_cast<unsigned long long>(got), static_cast<unsigned long long>(ref));
                    CHECK(got == ref);
                    CHECK(expose);
                    CHECK(mist == want_mist);
                    return submits;
                };
                km("km_fill", [](RenderSettings& r) { r.halation_amount = 0.5; }, true);
                {
                    const uint64_t n = km("km_hit_halation", [](RenderSettings& r) { r.halation_amount = 0.7; }, false);
                    CHECK(kMac || n == 1);
                }
                km("km_hit_lens_blur", [](RenderSettings& r) { r.lens_blur_um = 5; }, false);
                km("km_miss_wb_temperature_k", [](RenderSettings& r) {
                    r.wb_custom = true;
                    r.wb_temperature_k = 5000;
                }, true);
                km("km_miss_mist_strength", [](RenderSettings& r) { r.mist.strength = 0.6; }, true);
                km("km_miss_film", [](RenderSettings& r) { r.film = "kodak_gold_200"; }, true);
                km("km_hit_leak", [](RenderSettings& r) { r.marks.leak = {true, "auto", 1.0, 1.0, 9}; }, false);   // the light comes after the mist (spec item 158)
                km("km_miss_input", [&](RenderSettings&) {
                    qin = &b;
                    q.set_input(b, kW, kH, xy);
                }, true);
                km("km_miss_px", [&](RenderSettings&) { qpx = 2 * kPx; }, true);
                km("km_miss_boost", [](RenderSettings& r) { r.boost_ev = 1; }, true);   // the boost: no K1 path, no KM
                km("km_hit_after_boost", [](RenderSettings& r) {   // KM of km_miss_px, untouched by the boost frame
                    r.boost_ev = 0;
                    r.halation_amount = 0.9;
                }, false);
                km("km_not_exact", [](RenderSettings& r) { r.halation_amount = 0.8; }, true, false);   // KM: drag frames only
                // Task 2 review: KM with the scene stage on. km_hit_stage: a KM hit skips the scene stage (sharpening on) and
                // still equals a fresh drag Pipeline. km_lite_handoff (noise reduction on): a drag frame fills a lite K0 and KM, a
                // non-drag render makes K0 exact, a halation drag frame hits KM; K1 and K2 made from KM take its lite mark, so the
                // next non-drag render runs expose again and equals a fresh non-drag Pipeline.
                km("km_stage_fill", [](RenderSettings& r) { r.sharpen.amount = 60; }, true);
                km("km_hit_stage", [](RenderSettings& r) { r.halation_amount = 0.6; }, false);
                km("km_nr_fill", [](RenderSettings& r) {
                    r.sharpen = {};
                    r.scene.nr_luminance = 40;
                }, true);
                km("km_nr_exact", [](RenderSettings&) {}, true, false);
                km("km_nr_hit", [](RenderSettings& r) { r.halation_amount = 0.7; }, false);
                km("km_lite_handoff", [](RenderSettings&) {}, true, false);
                {   // km_freed: a mist-off render releases KM. Two fresh Pipelines, both drag lite, render bpm05 then mist off,
                    // one on the K1 path (KM) and one with the boost on (no K1 path, no KM; task 3: the same small mist spectra);
                    // the K1-path one's device bytes drop by KM (W x H x 12) more (the mist spectra go in both).
                    const auto drop = [&](bool k1_path) {
                        RenderSettings r;
                        r.auto_exposure = false;
                        r.mist = {true, "black_pro_mist", 0.5};
                        if (!k1_path) r.boost_ev = 1;
                        Pipeline p(ctx, baked);
                        p.configure(r);
                        p.set_input(a, kW, kH, xy);
                        p.set_drag_lite(true);
                        p.render_gpu(kPx);
                        r.mist.active = false;
                        p.configure(r);
                        const int64_t b0 = int64_t(ctx.counters().device_bytes);
                        p.render_gpu(kPx);
                        return b0 - int64_t(ctx.counters().device_bytes);
                    };
                    const int64_t km_drop = drop(true), boost_drop = drop(false);
                    std::printf("km_freed                   device bytes drop: K1 path %lld, boost %lld, KM %lld\n",
                                static_cast<long long>(km_drop), static_cast<long long>(boost_drop),
                                static_cast<long long>(int64_t(kW) * kH * 12));
                    CHECK(km_drop - boost_drop >= int64_t(kW) * kH * 12);
                }
            }
            {   // mist_lite (plan 23 task 3, P23-R2): drag frames compute both mists at kMistDragScale (1 since 2026-12-29: exact); the K1, K2 and KM
                // made so are lite and no non-drag render uses them. bpm05 and the enlarger's pro_mist, a Pipeline q of its own.
                const Vec2 xy{0.3457, 0.3585};
                const auto fresh_q = [&](const RenderSettings& r, bool lite) {
                    Pipeline p(ctx, baked);
                    p.configure(r);
                    p.set_input(a, kW, kH, xy);
                    p.set_drag_lite(lite);
                    p.render_gpu(kPx);
                    p.read_output(out);
                    return fnv1a64(out);
                };
                RenderSettings m;
                m.auto_exposure = false;
                m.mist = {true, "black_pro_mist", 0.5};
                m.enlarger_mist = {true, "pro_mist", 0.5};
                Pipeline q(ctx, baked);
                q.set_input(a, kW, kH, xy);
                struct Frame {
                    bool expose, mist;
                    uint64_t hash;
                };
                const auto frame = [&](const char* what, const std::function<void(RenderSettings&)>& edit, bool lite) {
                    edit(m);
                    q.configure(m);
                    q.set_drag_lite(lite);
                    ctx.take_profile();
                    q.render_gpu(kPx);
                    Frame f{false, false, 0};
                    for (const auto& r : ctx.take_profile()) {
                        f.expose = f.expose || r.label.starts_with("expose/");
                        f.mist = f.mist || r.label.starts_with("expose/mist");
                    }
                    q.read_output(out);
                    f.hash = fnv1a64(out);
                    std::printf("%-26s lite %d expose %d mist %d hash %016llx\n", what, int(lite), int(f.expose), int(f.mist),
                                static_cast<unsigned long long>(f.hash));
                    return f;
                };
                const Frame differs = frame("lite_differs", [](RenderSettings& r) {
                    r.wb_custom = true;
                    r.wb_temperature_k = 5000;
                }, true);
                const uint64_t exact = fresh_q(m, false);
                CHECK(differs.mist && differs.hash == exact);   // owner 2026-12-29: a drag frame is the exact picture (kMistDragScale 1)
                CHECK(differs.hash == fresh_q(m, true));
                const Frame not_exact = frame("lite_k1_not_exact", [](RenderSettings& r) { r.exposure_ev = 0.3; }, false);
                CHECK(not_exact.expose && not_exact.hash == fresh_q(m, false));   // the lite K1 (and K2) not used
                const Frame k1 = frame("lite_k1_lite", [](RenderSettings& r) { r.exposure_ev = 0.5; }, true);
                CHECK(!k1.expose);   // a drag frame takes the exact K1
                const Frame hit = frame("km_hit_after_lite", [](RenderSettings& r) { r.halation_amount = 0.6; }, true);
                CHECK(hit.expose && !hit.mist && hit.hash == fresh_q(m, true));   // KM of lite_differs
                const Frame after = frame("exact_after_km_hit", [](RenderSettings&) {}, false);
                CHECK(after.mist && after.hash == fresh_q(m, false));   // K1 and K2 made from the lite KM are lite
                {   // plan 23 task 3 review (minor 1): the enlarger mist alone. A drag frame's print mist is half size, and
                    // run_stage after it is exact again (pipeline.cpp run_stage resets lite_frame_)
                    RenderSettings e;
                    e.auto_exposure = false;
                    e.enlarger_mist = {true, "pro_mist", 0.5};
                    Pipeline pe(ctx, baked);
                    pe.configure(e);
                    pe.set_input(a, kW, kH, xy);
                    pe.set_drag_lite(true);
                    pe.render_gpu(kPx);
                    pe.read_output(out);
                    const uint64_t eh = fnv1a64(out);
                    std::printf("enlarger_mist_lite         hash %016llx\n", static_cast<unsigned long long>(eh));
                    CHECK(eh == fresh_q(e, false));   // the enlarger mist too
                    CHECK(eh == fresh_q(e, true));
                    const uint64_t staged = fnv1a64(pe.run_stage(Stage::PrintExpose, a, kW, kH, kPx));
                    Pipeline pf(ctx, baked);
                    pf.configure(e);
                    CHECK(staged == fnv1a64(pf.run_stage(Stage::PrintExpose, a, kW, kH, kPx)));   // full scale after a drag frame
                }
                {   // minor 2: boost on, so a small-mist frame stores only K2; its lite mark (k2.k1.lite) keeps a non-drag render off it
                    RenderSettings b;
                    b.auto_exposure = false;
                    b.mist = {true, "black_pro_mist", 0.5};
                    b.boost_ev = 1;
                    Pipeline pb(ctx, baked);
                    pb.configure(b);
                    pb.set_input(a, kW, kH, xy);
                    pb.set_drag_lite(true);
                    pb.render_gpu(kPx);
                    pb.set_drag_lite(false);
                    pb.render_gpu(kPx);
                    pb.read_output(out);
                    const uint64_t bh = fnv1a64(out);
                    std::printf("boost_k2_lite_not_exact    hash %016llx\n", static_cast<unsigned long long>(bh));
                    CHECK(bh == fresh_q(b, false));
                }
            }
            {   // kx (plan 24 task 14): KX, the picture before the masks of a drag frame with masks (set_drag_lite). Its own Pipeline q with
                // one brush mask (Contrast +30) and the enlarger mist; every render equals a fresh Pipeline's (drag lite as q's, the same
                // planes) bit for bit. A KX hit records no print_expose, scan, compress or encode scope; the mask tail runs on every frame.
                MaskPlanes mp(ctx);
                const auto with_stroke = [](RenderSettings& r, int n) {   // the brush part's one stroke, its first n points
                    Stroke st;
                    st.r = 0.08;
                    for (int i = 0; i < n; ++i) st.pts.push_back(pack_point({0.2 + 0.6 * i / 40.0, 0.5}));
                    MaskPart p;
                    p.id = 1;
                    p.kind = PartKind::brush;
                    p.strokes = {StrokeRef(st)};
                    Mask mk;
                    mk.id = 1;
                    mk.edit.contrast = 30;
                    mk.parts = {p};
                    r.masks = {mk};
                };
                const std::vector<float>* xin = &a;   // q's input, its output gamut and (when set) the digest q is configured with
                OutputGamut xgamut = OutputGamut::Oklch;
                std::optional<Digested> xdig;
                const auto fresh_x = [&](const RenderSettings& r, bool lite) {
                    Pipeline p(ctx, baked);
                    p.set_output_gamut(xgamut);
                    if (xdig) p.configure(*xdig);
                    else p.configure(r);
                    p.set_input(*xin, kW, kH);
                    set_masks_of(p, &mp, r, kW, kH, false);
                    p.set_drag_lite(lite);
                    p.render_gpu(kPx);
                    p.read_output(out);
                    return fnv1a64(out);
                };
                RenderSettings m;
                m.auto_exposure = false;
                m.enlarger_mist = {true, "pro_mist", 0.5};
                Pipeline q(ctx, baked);
                q.set_input(a, kW, kH);
                const auto kx = [&](const char* what, const std::function<void(RenderSettings&)>& edit, bool want_tail,
                                    bool lite = true) {
                    edit(m);
                    if (xdig) q.configure(*xdig);
                    else q.configure(m);
                    set_masks_of(q, &mp, m, kW, kH, false);
                    q.set_drag_lite(lite);
                    ctx.take_profile();
                    q.render_gpu(kPx);
                    bool tail = false, masks = false;
                    for (const auto& r : ctx.take_profile()) {
                        tail = tail || r.label.starts_with("print_expose") || r.label.starts_with("scan") ||
                               r.label.starts_with("compress") || r.label.starts_with("encode");
                        masks = masks || r.label.find("mask_blend") != std::string::npos;
                    }
                    q.read_output(out);
                    const uint64_t got = fnv1a64(out), ref = fresh_x(m, lite);
                    std::printf("%-26s lite %d tail %d (want %d) masks %d hash %016llx fresh %016llx\n", what, int(lite), int(tail),
                                int(want_tail), int(masks), static_cast<unsigned long long>(got), static_cast<unsigned long long>(ref));
                    CHECK(got == ref);
                    CHECK(tail == want_tail);
                    CHECK(masks);
                };
                kx("kx_fill", [&](RenderSettings& r) { with_stroke(r, 10); }, true);
                kx("kx_hit_brush", [&](RenderSettings& r) { with_stroke(r, 20); }, false);
                kx("kx_miss_contrast", [](RenderSettings& r) { r.edit.contrast = 20; }, true);
                kx("kx_hit_after_miss", [&](RenderSettings& r) { with_stroke(r, 25); }, false);
                kx("kx_miss_exposure", [](RenderSettings& r) { r.exposure_ev = 0.3; }, true);
                kx("kx_miss_film", [](RenderSettings& r) { r.film = "kodak_gold_200"; }, true);
                kx("kx_miss_output_space", [](RenderSettings& r) { r.output_space = "Display P3"; }, true);
                kx("kx_not_exact", [&](RenderSettings& r) { with_stroke(r, 30); }, true, false);   // KX: drag frames only
                kx("kx_hit_after_not_exact", [&](RenderSettings& r) { with_stroke(r, 35); }, false);   // the exact render left KX
                // review I1: another photo with the same settings; its exact render refills K2 and leaves KX, so only K2's key (the input)
                // keeps the next drag frame off the old photo's KX
                kx("kx_input_exact", [&](RenderSettings& r) {
                    xin = &b;
                    q.set_input(b, kW, kH);
                    with_stroke(r, 40);
                }, true, false);
                kx("kx_miss_input", [&](RenderSettings& r) { with_stroke(r, 45); }, true);
                kx("kx_hit_after_input", [&](RenderSettings& r) { with_stroke(r, 50); }, false);
                // review M2: the output gamut is no setting and not in K2: KX's key holds it
                kx("kx_miss_gamut", [&](RenderSettings& r) {
                    xgamut = OutputGamut::Cam16Classic;
                    q.set_output_gamut(xgamut);
                    with_stroke(r, 55);
                }, true);
                // review M3: configure(Digested) (a digest its settings do not give: a print filter moved) drops KX's key
                kx("kx_miss_digest", [&](RenderSettings& r) {
                    with_stroke(r, 60);
                    xdig = digest(r, data_dir());
                    xdig->m_filter_neutral += 5;
                }, true);
                xdig.reset();
                {   // kx_freed: a render without masks releases KX. Two fresh Pipelines with the masks, one drag lite (KX) and one not
                    // (no KX), then without masks; the lite one's device bytes drop by KX (W x H x 12) more (the m goes in both)
                    const auto drop = [&](bool lite) {
                        RenderSettings r = m;
                        Pipeline p(ctx, baked);
                        p.configure(r);
                        p.set_input(a, kW, kH);
                        set_masks_of(p, &mp, r, kW, kH, false);
                        p.set_drag_lite(lite);
                        p.render_gpu(kPx);
                        r.masks.clear();
                        p.configure(r);
                        set_masks_of(p, &mp, r, kW, kH, false);
                        const int64_t b0 = int64_t(ctx.counters().device_bytes);
                        p.render_gpu(kPx);
                        return b0 - int64_t(ctx.counters().device_bytes);
                    };
                    const int64_t kx_drop = drop(true), exact_drop = drop(false);
                    std::printf("kx_freed                   device bytes drop: lite %lld, exact %lld, KX %lld\n",
                                static_cast<long long>(kx_drop), static_cast<long long>(exact_drop),
                                static_cast<long long>(int64_t(kW) * kH * 12));
                    CHECK(kx_drop - exact_drop >= int64_t(kW) * kH * 12);
                }
                {   // kp (mask speed T3): a drag frame keeps the picture before the mask that changed and folds and blends from there
                    // only. `blends` = the masks blended by the frame; every frame equals a fresh Pipeline's (with the same mask view)
                    xgamut = OutputGamut::Oklch;
                    q.set_output_gamut(xgamut);
                    RenderSettings kr;
                    kr.auto_exposure = false;
                    for (int i = 1; i <= 3; ++i) {
                        Stroke st;
                        st.r = 0.08;
                        for (int k = 0; k <= 10; ++k) st.pts.push_back(pack_point({0.2 + 0.06 * k, 0.25 * i}));
                        MaskPart p;
                        p.id = i;
                        p.kind = PartKind::brush;
                        p.strokes = {StrokeRef(st)};
                        Mask mk;
                        mk.id = i;
                        mk.edit.contrast = 10.0 * i;
                        mk.parts = {p};
                        kr.masks.push_back(mk);
                    }
                    int view = -1;
                    const auto kp = [&](const char* what, const std::function<void(RenderSettings&)>& edit, int want_blends) {
                        edit(kr);
                        q.configure(kr);
                        set_masks_of(q, &mp, kr, kW, kH, false);
                        q.set_mask_view(view);
                        q.set_drag_lite(true);
                        ctx.take_profile();
                        q.render_gpu(kPx);
                        int blends = 0;
                        for (const auto& r : ctx.take_profile()) blends += r.label.ends_with("mask_blend") ? 1 : 0;
                        const bool viewed = q.mask_view() != nullptr;
                        q.read_output(out);
                        const uint64_t got = fnv1a64(out);
                        Pipeline p(ctx, baked);
                        p.set_output_gamut(xgamut);
                        p.configure(kr);
                        p.set_input(*xin, kW, kH);   // the input the kx cases left q with
                        set_masks_of(p, &mp, kr, kW, kH, false);
                        p.set_mask_view(view);
                        p.set_drag_lite(true);
                        p.render_gpu(kPx);
                        p.read_output(out);
                        const uint64_t ref = fnv1a64(out);
                        std::printf("%-26s blends %d (want %d) view %d hash %016llx fresh %016llx\n", what, blends, want_blends, int(viewed),
                                    static_cast<unsigned long long>(got), static_cast<unsigned long long>(ref));
                        CHECK(got == ref);
                        CHECK(blends == want_blends);
                        CHECK(viewed == (view >= 0));
                    };
                    const auto amount = [](int i, double v) { return [i, v](RenderSettings& r) { r.masks[size_t(i)].amount = v; }; };
                    kp("kp_fill", amount(2, 90), 3);
                    kp("kp_store", amount(2, 80), 3);                   // mask 3 changed: the picture before it is kept
                    kp("kp_hit", amount(2, 70), 1);
                    kp("kp_miss_other", amount(0, 90), 3);              // another mask changed
                    kp("kp_store_again", amount(2, 60), 3);
                    kp("kp_hit_again", amount(2, 50), 1);
                    kp("kp_miss_order", [](RenderSettings& r) { std::swap(r.masks[0], r.masks[1]); }, 3);
                    kp("kp_store_order", amount(2, 40), 3);
                    view = kr.masks[2].id;                              // viewed mask after the kept picture: still a hit
                    kp("kp_hit_view_last", amount(2, 30), 1);
                    view = kr.masks[0].id;                              // viewed mask inside the kept picture: its m is made again
                    kp("kp_miss_view_first", amount(2, 20), 3);
                    view = -1;
                    kp("kp_miss_tail", [](RenderSettings& r) { r.edit.contrast = 20; }, 3);   // KX itself is made again
                    q.set_mask_view(-1);
                }
            }
            {   // drag_warm (mask speed T1): after an exact render, the render thread's idle drag frame and warm_drag_mist. q's next drag
                // frames build no mist spectra and run no tail on a brush change, and are the bits of a pipeline that was not warmed; an
                // exact render afterwards is a fresh one's.
                MaskPlanes mp(ctx);
                RenderSettings m;
                m.auto_exposure = false;
                m.mist = {true, "pro_mist", 0.5};
                m.enlarger_mist = {true, "pro_mist", 1.0};   // another strength: the two mists do not share spectra
                const auto stroke = [&](int n) {
                    Stroke st;
                    st.r = 0.08;
                    for (int i = 0; i < n; ++i) st.pts.push_back(pack_point({0.2 + 0.6 * i / 40.0, 0.5}));
                    MaskPart p;
                    p.id = 1, p.kind = PartKind::brush, p.strokes = {StrokeRef(st)};
                    Mask mk;
                    mk.id = 1, mk.edit.contrast = 30, mk.parts = {p};
                    m.masks = {mk};
                };
                const auto drag = [&](Pipeline& p, bool lite, std::string* labels = nullptr) {
                    p.configure(m);
                    set_masks_of(p, &mp, m, kW, kH, false);
                    p.set_drag_lite(lite);
                    ctx.take_profile();
                    p.render_gpu(kPx);
                    for (const auto& r : ctx.take_profile())
                        if (labels) *labels += r.label + "\n";
                    p.set_drag_lite(false);
                    p.read_output(out);
                    return fnv1a64(out);
                };
                Pipeline q(ctx, baked), cold(ctx, baked);
                q.set_input(a, kW, kH);
                cold.set_input(a, kW, kH);
                stroke(10);
                drag(q, false);
                drag(cold, false);
                drag(q, true);
                q.warm_drag_mist(kPx);
                std::string brush, film;
                stroke(20);
                CHECK(drag(q, true, &brush) == drag(cold, true));
                CHECK(brush.find("print_expose") == std::string::npos);
                CHECK(brush.find("encode/encode") == std::string::npos);
                CHECK(brush.find("mask_blend") != std::string::npos);
                m.film_exposure_ev = 0.3;   // K1 and KM miss: the camera mist runs
                CHECK(drag(q, true, &film) == drag(cold, true));
                CHECK(film.find("expose/mist/") != std::string::npos);
                CHECK(film.find("fft_kernel") == std::string::npos);
                Pipeline exact(ctx, baked);
                exact.set_input(a, kW, kH);
                CHECK(drag(q, false) == drag(exact, false));
                std::printf("drag_warm ok\n");
            }
            {   // moire (plan 25b task 3, P25b-R8): the masks whose moire pass runs (id, show, amount, moire, parts) and the frame are in K1's
                // key and KT's, K0's key is not moved. A Pipeline q with a moire mask (radial + brush) and a moire-0 mask (brush, Contrast);
                // every render equals a fresh Pipeline's bit for bit. scene_nr / scene_haze in the profile: the noise reduction ran / Dehaze
                // computed T.
                MaskPlanes mp(ctx);
                Mat3 frame = mask_frame(RenderSettings{}, kW, kH, false);
                const auto line = [](int n, double y) {   // one stroke of n points along y
                    Stroke st;
                    st.r = 0.06;
                    for (int i = 0; i < n; ++i) st.pts.push_back(pack_point({0.2 + 0.6 * i / 40.0, y}));
                    return StrokeRef(st);
                };
                RenderSettings m;
                m.auto_exposure = false;
                {
                    Mask mo;
                    mo.id = 1, mo.moire = 40, mo.amount = 80;
                    MaskPart r;
                    r.id = 1, r.kind = PartKind::radial, r.centre = {0.45, 0.5}, r.rx = 0.3, r.ry = 0.2, r.feather = 0.5;
                    MaskPart b;
                    b.id = 2, b.kind = PartKind::brush, b.strokes = {line(10, 0.3)};
                    mo.parts = {r, b};
                    Mask plain;
                    plain.id = 2, plain.edit.contrast = 20;
                    MaskPart pb;
                    pb.id = 3, pb.kind = PartKind::brush, pb.strokes = {line(10, 0.7)};
                    plain.parts = {pb};
                    m.masks = {mo, plain};
                }
                const auto fresh_m = [&](const RenderSettings& r) {
                    Pipeline p(ctx, baked);
                    p.configure(r);
                    p.set_input(a, kW, kH);
                    p.set_masks(&mp, frame, kW, kH);
                    p.render_gpu(kPx);
                    p.read_output(out);
                    return fnv1a64(out);
                };
                Pipeline q(ctx, baked);
                q.set_input(a, kW, kH);
                struct Seen {
                    bool nr = false, haze = false, moire = false;
                };
                const auto mr = [&](const char* what, const std::function<void(RenderSettings&)>& edit, Path want) {
                    edit(m);
                    q.configure(m);
                    q.set_masks(&mp, frame, kW, kH);
                    ctx.take_profile();
                    q.render_gpu(kPx);
                    bool expose = false, develop = false;
                    Seen sn;
                    for (const auto& r : ctx.take_profile()) {
                        expose = expose || r.label.starts_with("expose/");
                        develop = develop || r.label.starts_with("develop/");
                        sn.nr = sn.nr || r.label.find("scene_nr/") != std::string::npos;
                        sn.haze = sn.haze || r.label.find("scene_haze/") != std::string::npos;
                        sn.moire = sn.moire || r.label.find("scene_moire/") != std::string::npos;
                    }
                    const Path path = expose ? Path::Full : develop ? Path::K1 : Path::K2;
                    q.read_output(out);
                    const uint64_t got = fnv1a64(out), ref = fresh_m(m);
                    std::printf("%-30s path %-4s (want %-4s) nr %d haze %d moire %d hash %016llx fresh %016llx\n", what, name(path),
                                name(want), int(sn.nr), int(sn.haze), int(sn.moire), static_cast<unsigned long long>(got),
                                static_cast<unsigned long long>(ref));
                    CHECK(got == ref);
                    CHECK(path == want);
                    return sn;
                };
                CHECK(mr("moire_fill", [](RenderSettings&) {}, Path::Full).moire);
                CHECK(!mr("moire_same", [](RenderSettings&) {}, Path::K2).moire);
                // moire_k1_miss
                mr("moire_k1_miss moire 50", [](RenderSettings& r) { r.masks[0].moire = 50; }, Path::Full);
                mr("moire_k1_miss amount 60", [](RenderSettings& r) { r.masks[0].amount = 60; }, Path::Full);
                mr("moire_k1_miss radial moved", [](RenderSettings& r) { r.masks[0].parts[0].centre = {0.5, 0.5}; }, Path::Full);
                mr("moire_k1_miss stroke longer", [&](RenderSettings& r) { r.masks[0].parts[1].strokes = {line(20, 0.3)}; }, Path::Full);
                CHECK(!mr("moire_k1_miss hidden", [](RenderSettings& r) { r.masks[0].show = false; }, Path::Full).moire);
                mr("moire_k1_miss shown", [](RenderSettings& r) { r.masks[0].show = true; }, Path::Full);
                mr("moire_k1_miss frame", [&](RenderSettings&) {
                    RenderSettings g;
                    g.geometry.w = 0.9, g.geometry.h = 0.9;
                    frame = mask_frame(g, kW, kH, false);
                }, Path::Full);
                // moire_k2_hit
                mr("moire_k2_hit contrast", [](RenderSettings& r) { r.masks[0].edit.contrast = 25; }, Path::K2);
                mr("moire_k2_hit plain stroke", [&](RenderSettings& r) { r.masks[1].parts[0].strokes = {line(25, 0.7)}; }, Path::K2);
                // moire_k0_hit
                CHECK(mr("moire_k0 nr on", [](RenderSettings& r) { r.scene.nr_luminance = 30; }, Path::Full).nr);
                {
                    const Seen sn = mr("moire_k0_hit moire 45", [](RenderSettings& r) { r.masks[0].moire = 45; }, Path::Full);
                    CHECK(!sn.nr && sn.moire);
                }
                // moire_kt
                CHECK(mr("moire_kt dehaze on", [](RenderSettings& r) { r.scene.dehaze = 30; }, Path::Full).haze);
                CHECK(!mr("moire_kt dehaze 40 (KT hit)", [](RenderSettings& r) { r.scene.dehaze = 40; }, Path::Full).haze);
                {
                    const Seen sn = mr("moire_kt moire 55 (KT miss)", [](RenderSettings& r) { r.masks[0].moire = 55; }, Path::Full);
                    CHECK(sn.haze && !sn.nr && sn.moire);
                }
            }
            ctx.set_profiling(false);
            {   // Task 6b review (minor 1): Portra with the DIR diffusion and its tail at 1e6 um (the settings' top): the
                // render returns, the readback is the image's size, every value finite
                RenderSettings big;
                big.auto_exposure = false;
                big.dir_diffusion_size_um = big.dir_diffusion_tail_um = 1e6;
                Pipeline p(ctx, baked);
                p.configure(big);
                p.set_input(a, kW, kH);
                p.render_gpu(kPx);
                std::vector<float> o(size_t(kW) * kH * 3, NAN);
                p.read_output(o);
                const bool finite = std::all_of(o.begin(), o.end(), [](float v) { return std::isfinite(v); });
                std::printf("dir diffusion 1e6 um: %zu values, finite %d\n", o.size(), int(finite));
                CHECK(o.size() == a.size() && finite);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
