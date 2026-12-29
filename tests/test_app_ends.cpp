// app_ends (P8-R32, owner check S1): measure_ends on the GPU (validation on), no window, no photo. (a) The default
// settings' ends; a white end below 252.5/255 in every channel means the old rule's bin 255 could not be reached under
// the print (S1). (b) For four film/paper pairs and the exposure ends, kEndsBright is past the shoulder (2^34 and 2^38
// give the same white within 1e-4) and a black input is the toe (0 and 2^-30 give the same black within 1e-4), black
// below white in each channel. (c) The same with a white-balance shift, from two as-shot lights (the same ends within
// 1e-4). (d) Recorded only (pre-flight 3 F60): the
// default black end with the mean glare (measure_ends) and without glare (the same 2x1 render). (e) boost_ev set: the
// boost (y = x up to its onset, y >= x above) moves neither end whatever its reference (the image maximum): the ends
// equal the unboosted ones, and a photo-like picture with its own reference maps its black pixel to the black end.
// (f) The half-bin windows sit on the screen's ends: uniform frames rendered as the screen renders them (spatial and
// stochastic effects on) put >= 25 % of their samples in each channel's window. ae_ends, meter_clamp (plan 11 task 4):
// the stored auto exposure in the ends' gain; meter_ae holds its EV to +-20. marks_ends (plan 15 task 5): the marks off.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/ends.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/white_balance.hpp"
#include "tests/check.hpp"
#include "tests/scene.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr float kBrighter = 274877906944.0f;        // 2^38
constexpr float kDarkInput = 1.0f / 1073741824.0f;   // 2^-30

void print(const std::string& name, const ScopeEnds& e) {
    std::printf("%-40s black %.6f %.6f %.6f (bins %.2f %.2f %.2f) white %.6f %.6f %.6f (bins %.2f %.2f %.2f)\n",
                name.c_str(), e.black[0], e.black[1], e.black[2], e.black[0] * 255, e.black[1] * 255,
                e.black[2] * 255, e.white[0], e.white[1], e.white[2], e.white[0] * 255, e.white[1] * 255,
                e.white[2] * 255);
}

// (b), (c): the ends of s hold; returns them.
ScopeEnds check_ends(Pipeline& p, const std::string& name, const RenderSettings& s, std::optional<Vec2> as_shot) {
    const ScopeEnds e = measure_ends(p, s, as_shot);
    const ScopeEnds brighter = measure_ends(p, s, as_shot, kBrighter);
    const ScopeEnds darker = measure_ends(p, s, as_shot, kEndsBright, kDarkInput);
    float white_d = 0, black_d = 0;
    for (size_t c = 0; c < 3; ++c) {
        white_d = std::max(white_d, std::abs(e.white[c] - brighter.white[c]));
        black_d = std::max(black_d, std::abs(e.black[c] - darker.black[c]));
        CHECK(e.black[c] < e.white[c]);
    }
    print(name, e);
    std::printf("%-40s white 2^34 vs 2^38 %.3g, black 0 vs 2^-30 %.3g\n", "", white_d, black_d);
    if (!(white_d <= 1e-4f)) std::cerr << name << ": the bright input is not past the shoulder\n";
    if (!(black_d <= 1e-4f)) std::cerr << name << ": the dark input is not at the toe\n";
    CHECK(white_d <= 1e-4f);
    CHECK(black_d <= 1e-4f);
    return e;
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            Pipeline p(ctx, baked);

            // (a)
            const RenderSettings base;
            const ScopeEnds d = measure_ends(p, base, std::nullopt);
            print("default (portra_400 -> portra_endura)", d);
            for (size_t c = 0; c < 3; ++c) CHECK(d.white[c] < 252.5f / 255);
            std::printf("S1: the default white end is below 252.5/255 in every channel: %s\n",
                        std::all_of(d.white.begin(), d.white.end(), [](float v) { return v < 252.5f / 255; })
                            ? "yes"
                            : "no");
            // tone_ends (P11-R4): the Tone Curve is on rgb_out, so the ends follow it: rgb points (0, 0.1), (1, 1)
            {
                RenderSettings tone = base;
                tone.tone_curve.rgb.points = {{0, 0.1}, {1, 1}};
                const ScopeEnds t = measure_ends(p, tone, std::nullopt);
                print("tone_ends: rgb (0, 0.1), (1, 1)", t);
                for (size_t c = 0; c < 3; ++c) CHECK(t.black[c] >= 0.1f - 1e-6f);
            }
            // edit_ends (plan 12 task 2, P12-R3): the edit layer is on rgb_out too, so the ends follow it as the Tone
            // Curve's do: whites +50 maps every encoded value >= 0.5 to 1, so the white end is 1.0 in every channel
            {
                RenderSettings edit = base;
                edit.edit.whites = 50;
                const ScopeEnds t = measure_ends(p, edit, std::nullopt);
                print("edit_ends: whites +50", t);
                for (size_t c = 0; c < 3; ++c) CHECK(t.white[c] == 1.0f);
            }
            // marks_ends (plan 15 task 5, P15-R8): the ends are measured with the marks off. A border, a light leak and a
            // date stamp give the same ends as none
            {
                RenderSettings marked = base;
                marked.marks.border = {"white", 0.15};
                marked.marks.leak = {true, "bands", 4.0, 3.0, 9};
                marked.marks.stamp.active = true;
                p.set_stamp_text("'26 11 29");
                const ScopeEnds m = measure_ends(p, marked, std::nullopt);
                p.set_stamp_text("");
                print("marks_ends: border, leak, stamp", m);
                CHECK(m.black == d.black && m.white == d.white);
                marked.marks.border.style = "film35";
                const ScopeEnds f = measure_ends(p, marked, std::nullopt);
                CHECK(f.black == d.black && f.white == d.white);
            }
            // ae_ends (P11-R8, Task 4): the ends take the screen's gain, the stored auto exposure included: ae on with
            // ae_ev x renders bit for bit as ae_ev 0 with exposure_ev + x. Mid inputs (0.01, 0.18), off the toe and
            // the shoulder, so the gain shows (the default inputs are gain-blind by design).
            {
                RenderSettings ae = base, folded = base;
                ae.auto_exposure = folded.auto_exposure = true;
                ae.ae_ev = 1.25;
                folded.exposure_ev += 1.25;
                const ScopeEnds a = measure_ends(p, ae, std::nullopt, 0.18f, 0.01f);
                const ScopeEnds f = measure_ends(p, folded, std::nullopt, 0.18f, 0.01f);
                const ScopeEnds z = measure_ends(p, base, std::nullopt, 0.18f, 0.01f);
                print("ae_ends: ae on, ae_ev 1.25", a);
                CHECK(a.black == f.black && a.white == f.white);
                CHECK(a.white != z.white);   // the gain moved them
            }
            // meter_clamp (P11-R7, Task 4): a near-black preview meters past +20 EV; meter_ae holds it at 20 (the
            // settings' range), a bright one past -20 at -20
            {
                AePreview dark{std::vector<double>(8 * 6 * 3, 1e-9), 8, 6}, bright{std::vector<double>(8 * 6 * 3, 1e9), 8, 6};
                const RenderSettings film;
                const Digested dg = digest(film, data_dir());
                const FilmingConstants& f = shared_filming(dg, baked);
                const double raw_dark = measure_raw_autoexposure_ev(dark.prophoto, 8, 6, f),
                             raw_bright = measure_raw_autoexposure_ev(bright.prophoto, 8, 6, f);
                std::printf("meter_clamp: raw %.3f %.3f\n", raw_dark, raw_bright);
                CHECK(raw_dark > 20 && raw_bright < -20);
                CHECK(meter_ae(dark, film.film, film.camera_filter, baked, data_dir()) == 20.0);
                CHECK(meter_ae(bright, film.film, film.camera_filter, baked, data_dir()) == -20.0);
            }
            // ae_filter (plan 13 task 5, P13-R4): the metering is through the camera filter. A blue scene through a red filter
            // meters darker than through none; the app's value is the engine's own filtered metering (shared_filming of the
            // film and the filter), not the unfiltered one
            {
                AePreview scene{std::vector<double>(8 * 6 * 3), 8, 6};
                for (size_t i = 0; i < scene.prophoto.size(); i += 3)
                    scene.prophoto[i] = 0.02, scene.prophoto[i + 1] = 0.12 + 0.002 * double(i), scene.prophoto[i + 2] = 0.4;
                for (const char* f : {"hoya_r1", "hoya_y2"}) {
                    RenderSettings s;
                    s.camera_filter = f;
                    const double own = std::clamp(
                        measure_raw_autoexposure_ev(scene.prophoto, 8, 6, shared_filming(digest(s, data_dir()), baked)), -20.0, 20.0);
                    const double none = meter_ae(scene, s.film, "none", baked, data_dir());
                    const double filtered = meter_ae(scene, s.film, f, baked, data_dir());
                    std::printf("ae_filter: %s none %.4f filtered %.4f\n", f, none, filtered);
                    CHECK(filtered == own);
                    CHECK(filtered != none);
                }
            }

            // (b)
            struct Pair {
                const char *film, *print;
                bool scan_film;
            };
            const Pair pairs[] = {{"kodak_portra_400", "kodak_portra_endura", false},
                                  {"kodak_vision3_250d", "kodak_2383", false},
                                  {"kodak_portra_800", "kodak_ultra_endura", false},
                                  {"fujifilm_provia_100f", "kodak_portra_endura", true}};
            struct Ev {
                double exposure, film;
            };
            const Ev evs[] = {{0, 0}, {-5, 0}, {5, 0}, {0, -20}, {0, 20}};
            for (const Pair& pair : pairs)
                for (const Ev& ev : evs) {
                    RenderSettings s;
                    s.film = pair.film, s.print = pair.print, s.scan_film = pair.scan_film;
                    s.exposure_ev = ev.exposure, s.film_exposure_ev = ev.film;
                    char name[96];
                    std::snprintf(name, sizeof name, "%s -> %s ev %+g film %+g", pair.film,
                                  pair.scan_film ? "scan" : pair.print, ev.exposure, ev.film);
                    check_ends(p, name, s, std::nullopt);
                }

            // (c)
            RenderSettings wb;
            wb.wb_custom = true;
            wb.wb_temperature_k = 3200;
            const ScopeEnds day = check_ends(p, "default, wb 3200 K from daylight", wb, kDaylightXy);
            // Another photo's as-shot light under the same custom WB (Task 20 follow-up): the same ends, since both
            // inputs stay past the film's ends whatever the WB matrix does; the GPU thread measures again at each Load
            // all the same (gui_open's clip_ends checks that).
            const ScopeEnds tungsten = check_ends(p, "default, wb 3200 K from tungsten", wb, kTungstenXy);
            float as_shot_d = 0;
            for (size_t c = 0; c < 3; ++c)
                as_shot_d = std::max({as_shot_d, std::abs(day.black[c] - tungsten.black[c]),
                                      std::abs(day.white[c] - tungsten.white[c])});
            std::printf("wb 3200 K, ends from daylight vs from tungsten %.3g\n", as_shot_d);
            CHECK(as_shot_d <= 1e-4f);

            // (d) recorded: the mean glare's lift, the same 2x1 picture without glare (stochastic effects off)
            RenderSettings no_glare = base;
            no_glare.spatial_effects = no_glare.stochastic_effects = false;
            const float aces[6] = {0, 0, 0, kEndsBright, kEndsBright, kEndsBright};
            p.set_input(aces, 2, 1);
            p.configure(no_glare);
            p.render_gpu();
            float out[6];
            p.read_output(out);
            std::printf("black end without glare        %.6f %.6f %.6f (bins %.2f %.2f %.2f)\n", out[0], out[1], out[2],
                        out[0] * 255, out[1] * 255, out[2] * 255);
            std::printf("black end with the mean glare  %.6f %.6f %.6f (bins %.2f %.2f %.2f; +%.2f %.2f %.2f bins)\n",
                        d.black[0], d.black[1], d.black[2], d.black[0] * 255, d.black[1] * 255, d.black[2] * 255,
                        (d.black[0] - out[0]) * 255, (d.black[1] - out[1]) * 255, (d.black[2] - out[2]) * 255);

            // (e) boost_ev 3: the 2x1's own reference (the bright input) gives the unboosted ends ...
            for (const Pair& pair : pairs) {
                RenderSettings s;
                s.film = pair.film, s.print = pair.print, s.scan_film = pair.scan_film;
                const ScopeEnds off = measure_ends(p, s, std::nullopt);
                s.boost_ev = 3;
                const ScopeEnds on = measure_ends(p, s, std::nullopt);
                float diff = 0;
                for (size_t c = 0; c < 3; ++c)
                    diff = std::max({diff, std::abs(on.black[c] - off.black[c]), std::abs(on.white[c] - off.white[c])});
                std::printf("boost_ev 3, %-22s ends vs unboosted %.3g\n", pair.film, diff);
                CHECK(diff <= 1e-4f);
            }
            // ... and a photo-like picture (the bit-exact scene, bright points up to 200) with one black pixel, under
            // its own far smaller reference, renders that pixel as the black end.
            RenderSettings photo = base;
            photo.boost_ev = 3;
            photo.spatial_effects = photo.grain_active = false;   // no pixel mixes with the black one
            photo.glare_roughness = 0;                            // and the glare is its mean, as in measure_ends
            std::vector<float> pic = scene(64, 64), rgb(pic.size());
            pic[0] = pic[1] = pic[2] = 0;
            p.set_input(pic, 64, 64);
            p.configure(photo);
            p.render_gpu();
            p.read_output(rgb);
            float diff = 0;
            for (size_t c = 0; c < 3; ++c) diff = std::max(diff, std::abs(rgb[c] - d.black[c]));
            std::printf("boost_ev 3, photo-like picture's black pixel vs the black end %.3g\n", diff);
            CHECK(diff <= 1e-4f);

            // (f) The windows sit on the screen's ends (Task 20 fix round 1): per pair, a 64x64 uniform frame of ACES 0
            // and one of kEndsBright rendered with the screen's settings (spatial and stochastic effects on, a 4256 px
            // wide photo's pixel size) put >= 25 % of their samples, per channel, in the half-bin window of the black
            // end and of the white end (clip_counts, the triangles' own count).
            constexpr int kN = 64;
            for (const Pair& pair : pairs) {
                RenderSettings s;
                s.film = pair.film, s.print = pair.print, s.scan_film = pair.scan_film;
                const ScopeEnds ends = measure_ends(p, s, std::nullopt);
                std::array<double, 3> share[2];   // [0 frame: black window, bright frame: white window][channel]
                for (int f = 0; f < 2; ++f) {
                    const std::vector<float> in(size_t(kN) * kN * 3, f == 0 ? 0.f : kEndsBright);
                    std::vector<float> out(in.size());
                    p.set_input(in, kN, kN);
                    p.configure(s);
                    p.render_gpu(35000.0 / 4256);
                    p.read_output(out);
                    ScopeData h;   // as scopes.comp counts it
                    h.pass = display::ScopePass::Histogram;
                    h.samples = kN * kN;
                    h.counts.assign(size_t(display::kHistBins) * 4, 0);
                    h.ends = ends;
                    for (size_t i = 0; i < out.size(); ++i)
                        ++h.counts[(i % 3) * 256 + std::min(unsigned(std::clamp(out[i], 0.f, 1.f) * 255.f + 0.5f), 255u)];
                    const ClipCounts n = clip_counts(h);
                    for (size_t c = 0; c < 3; ++c)
                        share[f][c] = double(f == 0 ? n.shadows[c] : n.highlights[c]) / h.samples;
                }
                std::printf("%-22s screen share in the black window %.3f %.3f %.3f, white window %.3f %.3f %.3f\n",
                            pair.film, share[0][0], share[0][1], share[0][2], share[1][0], share[1][1], share[1][2]);
                for (const auto& f : share)
                    for (const double v : f) CHECK(v >= 0.25);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "app_ends: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
