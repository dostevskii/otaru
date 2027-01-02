// test_size_change: one Pipeline renders a synthetic ACES image of size A (96x64), then a larger B (160x200), then A
// again, with spatial effects at their defaults plus camera and enlarger mist active (the FFT grids grow, then are
// reused for the smaller size). The last A render must be bit-identical to a fresh Pipeline's A render, and no output
// may be non-finite. Oracle-free.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/mask_planes.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iostream>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

// Smooth gradients plus a bright spot, so halation, mist and the boost have something to act on.
std::vector<float> synth(int w, int h) {
    std::vector<float> v(size_t(w) * size_t(h) * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float fx = float(x) / float(w), fy = float(y) / float(h);
            const bool spot = std::abs(x - w / 3) <= 2 && std::abs(y - h / 2) <= 2;
            float* p = &v[(size_t(y) * size_t(w) + size_t(x)) * 3];
            p[0] = spot ? 20.0f : 0.05f + 0.4f * fx;
            p[1] = spot ? 20.0f : 0.05f + 0.4f * fy;
            p[2] = spot ? 20.0f : 0.05f + 0.2f * (fx + fy);
        }
    return v;
}

long nonfinite(const std::vector<float>& v) {
    return std::count_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x); });
}

}  // namespace

int main() {
    try {
        otaru::RenderSettings s;
        s.mist.active = true;
        s.enlarger_mist.active = true;
        const auto baked = otaru::load_baked(otaru::data_root());
        const auto a = synth(96, 64), b = synth(160, 200);
        otaru::gpu::Context ctx(true);
        {
            otaru::Pipeline pipe(ctx, baked), fresh(ctx, baked);
            pipe.configure(s);
            fresh.configure(s);
            const auto a1 = pipe.render(a, 96, 64);
            const auto b1 = pipe.render(b, 160, 200);
            const auto a2 = pipe.render(a, 96, 64);
            const auto ref = fresh.render(a, 96, 64);
            std::printf("non-finite: A1 %ld, B %ld, A2 %ld, fresh A %ld\n", nonfinite(a1.rgb_out), nonfinite(b1.rgb_out),
                        nonfinite(a2.rgb_out), nonfinite(ref.rgb_out));
            CHECK_EQ(nonfinite(a1.rgb_out) + nonfinite(b1.rgb_out) + nonfinite(a2.rgb_out) + nonfinite(ref.rgb_out), 0L);
            CHECK_EQ(b1.rgb_out.size(), b.size());
            CHECK(a1.rgb_out == ref.rgb_out);   // grids sized for A, rendered first
            CHECK(a2.rgb_out == ref.rgb_out);   // grids grown for B, then A again
        }
        // Persistent buffers (P5-R2/Task 4): 1024x683, 683x1024, 1024x683, 517x301 for 20 laps on one Pipeline. Every
        // render equals the first of its size; from the second lap on nothing is allocated and device memory stays flat.
        // Mist is off here: its kernel-spectrum cache holds two (settings, size) entries, so three sizes in turn rebuild
        // (and allocate) on every call.
        {
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(otaru::RenderSettings{});
            const std::pair<int, int> sizes[] = {{1024, 683}, {683, 1024}, {1024, 683}, {517, 301}};
            std::vector<std::vector<float>> imgs;
            for (const auto& [w, h] : sizes) imgs.push_back(synth(w, h));
            const auto throws_logic = [](auto&& f) {
                try {
                    f();
                } catch (const std::logic_error&) {
                    return true;
                }
                return false;
            };
            std::vector<float> none(size_t(1024) * 683 * 3);
            CHECK(throws_logic([&] { pipe.output(); }));   // before any input
            CHECK(throws_logic([&] { pipe.read_output(none); }));
            std::vector<std::vector<float>> first(4);
            otaru::gpu::Counters base{};
            for (int lap = 0; lap < 20; ++lap) {
                for (size_t i = 0; i < 4; ++i) {
                    const auto [w, h] = sizes[i];
                    pipe.set_input(imgs[i], w, h);
                    if (lap < 2) {   // a new input hides the previous result until the next render_gpu
                        CHECK(throws_logic([&] { pipe.output(); }));
                        std::vector<float> o(size_t(w) * size_t(h) * 3);
                        CHECK(throws_logic([&] { pipe.read_output(o); }));
                    }
                    pipe.render_gpu();
                    CHECK_EQ(pipe.width(), w);
                    CHECK_EQ(pipe.height(), h);
                    std::vector<float> out(size_t(w) * size_t(h) * 3);
                    pipe.read_output(out);
                    CHECK_EQ(nonfinite(out), 0L);
                    if (lap == 0 && first[i].empty()) first[i] = out;
                    CHECK(out == first[i]);
                    if (i == 2) CHECK(out == first[0]);   // sizes 0 and 2 are the same image
                }
                if (lap == 1) base = ctx.counters();
                if (lap > 1) {
                    CHECK_EQ(ctx.counters().allocations, base.allocations);
                    CHECK(ctx.counters().device_bytes <= base.device_bytes);
                }
            }
            // A set_input that throws partway (one row wider than maxStorageBufferRange: gpu::Buffer refuses it before
            // allocating) leaves no input: width() 0, render_gpu and a downscale from it throw; the next set_input works.
            const uint64_t big_w = ctx.max_storage_buffer_range() / 12 + 1;
            CHECK(big_w <= uint64_t(INT_MAX));
            const std::span<const float> huge(imgs[0].data(), size_t(big_w) * 3);   // only its size is read
            bool refused = false;
            try {
                pipe.set_input(huge, int(big_w), 1);
            } catch (const std::runtime_error&) {
                refused = true;
            }
            CHECK(refused);
            CHECK(pipe.width() == 0 && pipe.height() == 0);
            CHECK(throws_logic([&] { pipe.render_gpu(); }));
            otaru::Pipeline pv(ctx, baked);
            pv.configure(otaru::RenderSettings{});
            CHECK(throws_logic([&] { pv.set_input_downscaled(pipe, 300); }));
            pipe.set_input(imgs[0], 1024, 683);
            pipe.render_gpu();
            std::vector<float> again(imgs[0].size());
            pipe.read_output(again);
            CHECK(again == first[0]);
        }
        // Plan 23b (P23b-R3): every non-drag render frees the mist grid and the FFT scratch (the next one allocates them again);
        // a Drag frame keeps them; a big photo's grid does not outlive a switch to a small photo or to mist off.
        {
            otaru::RenderSettings off;   // both mists off
            const auto big = synth(600, 400), small = synth(160, 200);
            const auto render_out = [](otaru::Pipeline& p) {
                p.render_gpu();
                std::vector<float> o(size_t(p.width()) * size_t(p.height()) * 3);
                p.read_output(o);
                return o;
            };
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(off);
            pipe.set_input(big, 600, 400);
            pipe.render_gpu();
            const uint64_t b_off = ctx.counters().device_bytes;
            pipe.configure(s);
            pipe.render_gpu();
            const auto a0 = ctx.counters().allocations;
            pipe.render_gpu();
            const auto a1 = ctx.counters().allocations;
            const uint64_t b_on = ctx.counters().device_bytes;
            std::printf("mist_memory: off %llu B, on (after a render) %llu B, allocations in the 2nd on-render %llu\n",
                        (unsigned long long)b_off, (unsigned long long)b_on, (unsigned long long)(a1 - a0));
            CHECK(a1 - a0 >= 2);   // the grid and the scratch were freed and are allocated again
            pipe.set_drag_lite(true);
            pipe.render_gpu();
            const auto d0 = ctx.counters().allocations;
            pipe.render_gpu();
            CHECK_EQ(ctx.counters().allocations, d0);   // a Drag frame keeps the grid
            const uint64_t b_drag = ctx.counters().device_bytes;   // with the 600x400 grid and scratch kept
            pipe.set_drag_lite(false);
            const auto after_drag = render_out(pipe);
            {
                otaru::Pipeline fresh(ctx, baked);   // gone again before the memory checks below
                fresh.configure(s);
                fresh.set_input(big, 600, 400);
                CHECK(after_drag == render_out(fresh));   // free, drag, free again: the same bits as a new pipeline
            }
            pipe.set_input(small, 160, 200);
            pipe.render_gpu();
            std::printf("mist_memory: small photo with mist on %llu B\n", (unsigned long long)ctx.counters().device_bytes);
            // The big grid did not stay: the per-size buffers are grow-only and the small photo's spectra are new, so "less than b_on"
            // cannot hold; the small photo adds well under what a kept 600x400 grid plus scratch would.
            CHECK(ctx.counters().device_bytes <= b_on + (1u << 20));
            CHECK(ctx.counters().device_bytes < b_drag);   // less than a frame that kept the big grid (b_on alone holds it too without R3)
            pipe.set_input(big, 600, 400);
            pipe.configure(off);
            pipe.render_gpu();
            std::printf("mist_memory: mist off again %llu B (first off %llu B)\n", (unsigned long long)ctx.counters().device_bytes,
                        (unsigned long long)b_off);
            CHECK(ctx.counters().device_bytes <= b_off + (1u << 20));   // only the twiddle tables stay
        }
        // Plan 31 task 8: a 10 MP picture with both mists under a budget that lacks one mist's spectra: the same bits as with room (the whole
        // render, again from its caches, and the reduced one), less of the card at the most, the spectra in system memory; with room again they
        // are on the card.
        uint64_t usage = 0, budget = 0;
        if (ctx.memory_budget(usage, budget)) {
            const int w = 3888, h = 2592;
            const auto img = synth(w, h);
            s.enlarger_mist.family = "glimmerglass";   // spectra of its own
            struct Run {
                std::vector<float> full, again, reduced;
                uint64_t peak;
                int64_t left;   // what they left on the card
                int64_t host;   // what the first two renders left in system memory, or took from it
            };
            const double px = otaru::pixel_size_um(s.film_format_mm, w, h);
            const otaru::MistBytes cam = otaru::mist_bytes(s.mist, px, w, h), print = otaru::mist_bytes(s.enlarger_mist, px, w, h);
            const uint64_t fast = std::max(cam.grid, print.grid) + cam.spectra + print.spectra + 4 * img.size() * sizeof(float);
            otaru::Pipeline pipe(ctx, baked);
            pipe.configure(s);
            const auto run = [&](bool tight, uint64_t held = 0) {   // held: the spectra on the card
                Run r;
                pipe.free_image();
                pipe.set_input(img, w, h);
                ctx.flush();
                ctx.memory_budget(usage, budget);
                ctx.limit_budget_for_test(tight ? usage + fast - held + otaru::kGpuHeadroom - cam.spectra : 0);
                ctx.reset_peaks();
                const uint64_t d0 = ctx.counters().device_bytes, h0 = ctx.counters().host_bytes;
                for (std::vector<float>* o : {&r.full, &r.again}) {
                    pipe.render_gpu();
                    o->resize(img.size());
                    pipe.read_output(*o);
                }
                r.peak = ctx.counters().device_peak - d0;
                r.left = int64_t(ctx.counters().device_bytes) - int64_t(d0);
                r.host = int64_t(ctx.counters().host_bytes) - int64_t(h0);
                r.reduced.resize(size_t(1944) * 1296 * 3);
                pipe.render_reduced_grain(1944, 1296, r.reduced);
                ctx.limit_budget_for_test(0);
                return r;
            };
            const int64_t both = int64_t(cam.spectra + print.spectra);
            const bool two = ctx.host_room(uint64_t(both));   // a Mac has one memory: the spectra stay, the picture is the same
            const Run tight = run(true), room = run(false), tight2 = run(true, uint64_t(both));
            const auto mib = [](auto b) { return double(b) / (1 << 20); };
            std::printf("card_short: peak %.0f MiB, with room %.0f, short again %.0f; spectra %.0f MiB, to system memory %.0f, %.0f, %.0f\n", mib(tight.peak),
                        mib(room.peak), mib(tight2.peak), mib(both), mib(tight.host), mib(room.host), mib(tight2.host));
            CHECK(tight.full == room.full && tight.again == room.full && room.again == room.full && tight2.full == room.full);
            CHECK(tight.reduced == room.reduced && tight2.reduced == room.reduced);
            CHECK(nonfinite(room.full) == 0 && tight.peak + uint64_t(both) < room.peak);
            CHECK(two ? tight.host == both && room.host == -both && tight2.host == both : !tight.host && !room.host && !tight2.host);
            CHECK(!two || tight.left < int64_t(img.size() * sizeof(float)));   // no scratch image buffer stays: the preview's mists need the room

            // The other programs' share decides too (4/5 of the card), and everything a render makes before its mists counts: noise reduction (K0),
            // Dehaze (KT), a moire and exposure mask (its m) with Texture and Clarity. The first render of a new pipeline, when the fast way's
            // measured peak would pass the limit by 8 MiB, takes the lean one; the same bits
            otaru::Mask mk;
            mk.id = 1, mk.moire = 60, mk.exposure_ev = 0.5;
            mk.edit.texture = 30, mk.edit.clarity = 30;
            otaru::MaskPart part;
            part.id = 1, part.kind = otaru::PartKind::linear, part.a = {0.2, 0.2}, part.b = {0.8, 0.7};
            mk.parts = {part};
            const uint64_t limit = ctx.card().bytes / 5 * 4;
            otaru::RenderSettings all = s, bw = s;
            all.scene.nr_luminance = 20, all.scene.dehaze = 20;
            all.masks = {mk};
            bw.film = "kodak_doublex", bw.print = "kodak_2302";
            for (const auto& [name, set] : {std::pair<const char*, const otaru::RenderSettings*>{"mists alone", &s}, {"everything", &all}, {"BW", &bw}}) {
                std::vector<float> want;
                uint64_t peak = 0;
                const auto first = [&](int64_t over) {   // over: the fast peak less the limit; true: the spectra are in system memory
                    otaru::MaskPlanes planes(ctx);
                    otaru::Pipeline p(ctx, baked);
                    p.configure(*set);
                    p.set_input(img, w, h);
                    p.set_masks(&planes, otaru::mask_frame(*set, w, h, false), w, h);
                    ctx.flush();
                    ctx.memory_budget(usage, budget);
                    ctx.faults_for_test().others = peak ? uint64_t(int64_t(limit) - int64_t(usage + peak) + over) : 0;
                    ctx.reset_peaks();
                    const uint64_t d0 = ctx.counters().device_bytes, h0 = ctx.counters().host_bytes;
                    p.render_gpu();
                    std::vector<float> out(img.size());
                    p.read_output(out);
                    const bool lean = ctx.counters().host_bytes > h0;
                    if (!peak) peak = ctx.counters().device_peak - d0, want = out;
                    std::printf("card_short: %s, %+lld MiB: peak %.0f MiB, %s, same bits %d\n", name, (long long)(over >> 20),
                                mib(ctx.counters().device_peak - d0), lean ? "lean" : "fast", int(out == want));
                    CHECK(out == want && nonfinite(out) == 0);
                    if (over > 0) {   // 64 MiB of room is not enough to bring the spectra back (no to and fro at the limit), 1 GiB is
                        for (const int64_t o : {int64_t(-64) << 20, int64_t(-1024) << 20}) {
                            ctx.flush();
                            const uint64_t was = ctx.counters().host_bytes;
                            otaru::RenderSettings next = *set;
                            next.exposure_ev += 0.25;   // the mists run again
                            p.configure(next);
                            ctx.faults_for_test().others = uint64_t(int64_t(limit) - int64_t(usage + peak) + o);
                            p.render_gpu();
                            ctx.flush();
                            std::printf("card_short: %s, after it %+lld MiB: %s\n", name, (long long)(o >> 20), ctx.counters().host_bytes < was ? "back" : "stays");
                            CHECK((ctx.counters().host_bytes < was) == (two && o < (int64_t(-512) << 20)));
                        }
                    }
                    ctx.faults_for_test() = {};
                    return lean;
                };
                CHECK(!first(0));   // nothing else on the card
                CHECK(first(int64_t(8) << 20) == two);
                CHECK(!first(int64_t(-1024) << 20));
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
