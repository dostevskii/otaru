// test_visible_area: Pipeline::set_drag_area. One Pipeline drags settings with only a part of the picture made after K2;
// inside the area every value must have the bits of a fresh Pipeline's whole render. Outside, some values must differ (the area was
// really used), or none where the whole picture has to be made. A render after the drag (a Release) is the fresh one everywhere.
// Oracle-free.
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <vector>

using namespace otaru;

int main() {
    try {
        gpu::Context ctx(true);
        {
            constexpr int kW = 1031, kH = 683;   // not whole workgroups
            constexpr double kPx = 5.12;         // a 33 MP photo's pixel size
            const Baked baked = load_baked(data_root());
            const std::vector<float> in = scene(kW, kH);
            std::vector<float> got(in.size()), want(in.size());
            const auto fresh = [&](const RenderSettings& s) {
                Pipeline p(ctx, baked);
                p.configure(s);
                p.set_input(in, kW, kH);
                p.render_gpu(kPx);
                p.read_output(want);
            };
            // values that differ inside / outside r
            const auto differ = [&](const Rect& r) {
                std::pair<size_t, size_t> n{};
                for (size_t i = 0; i < got.size(); ++i) {
                    if (std::bit_cast<uint32_t>(got[i]) == std::bit_cast<uint32_t>(want[i])) continue;
                    const int x = int(i / 3 % kW), y = int(i / 3 / kW);
                    ++(x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1 ? n.first : n.second);
                }
                return n;
            };
            const Rect areas[] = {{301, 203, 700, 477}, {0, 0, 130, 97}, {kW - 77, kH - 45, kW, kH}, {500, 0, 517, kH}, {640, 320, 641, 321}};
            struct Case {
                const char* name;
                std::function<void(RenderSettings&)> set;
                bool part;   // the area is used
            };
            const Case cases[] = {
                {"default", [](RenderSettings&) {}, true},
                {"cam mist, scan blur", [](RenderSettings& r) { r.mist.active = true, r.scanner_lens_blur = 0.9; }, true},
                {"unsharp 2.9, glare 2.5", [](RenderSettings& r) { r.unsharp_sigma = 2.9, r.glare_blur = 2.5, r.glare_percent = 0.4; }, true},
                {"contrast", [](RenderSettings& r) { r.edit.contrast = 25; }, true},
                {"no effects", [](RenderSettings& r) { r.stochastic_effects = r.spatial_effects = false; }, true},
                {"unsharp 4 (recursive)", [](RenderSettings& r) { r.unsharp_sigma = 4; }, false},
                {"clarity", [](RenderSettings& r) { r.edit.clarity = 40; }, false},
                {"enlarger mist", [](RenderSettings& r) { r.enlarger_mist.active = true; }, false},
            };
            const std::pair<const char*, std::function<void(RenderSettings&)>> drags[] = {
                {"print_exposure", [](RenderSettings& r) { r.print_exposure *= 1.1; }},
                {"exposure_ev", [](RenderSettings& r) { r.exposure_ev += 0.2; }},
                {"halation_amount", [](RenderSettings& r) { r.halation_amount *= 0.8; }},
            };
            for (const Case& c : cases) {
                RenderSettings s;
                s.auto_exposure = false;
                c.set(s);
                Pipeline p(ctx, baked);
                p.configure(s);
                p.set_input(in, kW, kH);
                p.render_gpu(kPx);
                for (const auto& [drag, step] : drags)
                    for (const Rect& r : areas) {
                        step(s);
                        fresh(s);
                        p.configure(s);
                        p.set_drag_area(r);
                        p.render_gpu(kPx);
                        p.read_output(got);
                        const auto [inside, outside] = differ(r);
                        std::printf("%-24s %-16s %4d,%3d %3dx%3d  differ inside %zu outside %zu\n", c.name, drag, r.x0, r.y0, r.x1 - r.x0,
                                    r.y1 - r.y0, inside, outside);
                        CHECK_EQ(inside, size_t(0));
                        CHECK((outside > 0) == c.part);
                        CHECK(p.area_used() == c.part);
                        // the Release: whole
                        p.set_drag_area({});
                        p.render_gpu(kPx);
                        p.read_output(got);
                        CHECK(differ({0, 0, kW, kH}).first == 0 && !p.area_used());
                    }
                // film None after a part: whole, and said so
                p.set_drag_area(areas[0]);
                p.render_gpu(kPx);
                CHECK(p.area_used() == c.part);
                s.film.clear();
                fresh(s);
                p.configure(s);
                p.render_gpu(kPx);
                p.read_output(got);
                CHECK(differ({0, 0, kW, kH}).first == 0 && !p.area_used());
            }
            {   // the camera mist's result is kept through an area drag (KM): the frames after the first run no mist, the bits stay the fresh
                // render's; what comes before the mist makes it again; the Release uses it and frees it
                RenderSettings s;
                s.auto_exposure = false;
                s.mist.active = true;
                Pipeline p(ctx, baked);
                p.configure(s);
                p.set_input(in, kW, kH);
                p.render_gpu(kPx);
                const auto frame = [&](const char* name, std::optional<Rect> area, bool mist_runs) {
                    fresh(s);
                    p.configure(s);
                    p.set_drag_area(area);
                    ctx.set_profiling(true);
                    ctx.take_profile();
                    p.render_gpu(kPx);
                    bool mist = false;
                    for (const auto& r : ctx.take_profile()) mist = mist || r.label.starts_with("expose/mist");
                    ctx.set_profiling(false);
                    p.read_output(got);
                    const size_t bad = differ(area.value_or(Rect{0, 0, kW, kH})).first;
                    std::printf("keeps the mist: %-28s mist %d differ inside %zu device bytes %llu\n", name, mist, bad,
                                static_cast<unsigned long long>(ctx.counters().device_bytes));
                    CHECK_EQ(bad, size_t(0));
                    CHECK(mist == mist_runs);
                };
                s.halation_amount = 0.9, frame("first frame", areas[0], true);
                s.halation_amount = 0.8, frame("halation", areas[0], false);
                s.halation_spatial_scale = 1.2, frame("halation size, another area", areas[1], false);
                s.mist.strength = 0.8, frame("mist strength", areas[1], true);
                s.halation_amount = 0.6, frame("halation again", areas[1], false);
                const uint64_t held = ctx.counters().device_bytes;
                s.halation_amount = 0.5, frame("Release", std::nullopt, false);
                CHECK_EQ(ctx.counters().device_bytes, held - uint64_t(kW) * kH * 12);
                s.halation_amount = 0.4, frame("a whole render after it", std::nullopt, true);
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
