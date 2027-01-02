// test_mist basic | kernel <units_root> | apply <units_root> | quarter_odd [<out_file>]
// basic: mist_kernel's gates (inactive, strength 0, spatial_scale 0 -> radius 0, no kernel) and, for the four families
// at their default settings on a 4256x2848 image at 35000/4256 um, the radii of research D (633 / 925 / 1423 capped /
// 1423 capped) and p_s of research B.3 (0.2275 / 0.2625 / 0.3675 / 0.35, relative |d| <= 1e-15), and the kernels'
// bits equal to the serial mist_kernel's (hash); then Mist's kernel-spectrum cache (see cache() and keep_two()), the drag
// approximation (drag()), the grid release (release()), the spectra in system memory (lean()), the GPU memory budget (budget()),
// the columns a band at a time (bands()) and the quadrant spectra on odd axes (quarter_odd()).
// quarter_odd: quarter_odd() alone, its output floats written to <out_file> when given.
// kernel: otaru::mist_kernel on every mist_kernel_<n> folder of tools/oracle/dump_spatial_units.py against spektrafilm's
// R (exact), p_s (relative |d| <= 1e-15) and (2R+1, 2R+1, 3) PSF (max |d| <= 1e-12 of max K).
// apply: otaru::Mist on every mist_<n> folder against apply_diffusion_filter_um of the float32 input in float64
// (max |d| <= 5e-5 of max |ref|).
// Prints each folder's max |d| with its (y, x, c) and both values; fails above tolerance, on any non-finite output,
// on a Vulkan validation error, or when no folder is found.
#include "check.hpp"
#include "scene.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/mist.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using otaru::gpu::Buffer;
using otaru::gpu::Context;
using otaru::gpu::Memory;

namespace {

uint64_t fnv1a64(const std::vector<double>& v) {
    uint64_t h = 14695981039346656037ull;
    for (double d : v) {
        unsigned char b[sizeof d];
        std::memcpy(b, &d, sizeof d);
        for (unsigned char c : b) {
            h ^= c;
            h *= 1099511628211ull;
        }
    }
    return h;
}

void basic() {
    otaru::MistSettings m;
    m.active = true;
    const double px = 35000.0 / 4256;
    struct Expect {
        const char* family;
        int radius;
        double ps;
        uint64_t bits;   // FNV-1a 64 of k's doubles from the serial mist_kernel (37dbe87): threads keep k bit-identical
    };
    for (const auto& [family, radius, ps, bits] :
         {Expect{"glimmerglass", 633, 0.2275, 0x79fe036f7ebf7087}, Expect{"black_pro_mist", 925, 0.2625, 0x0c82b639ac6cce38},
          Expect{"pro_mist", 1423, 0.3675, 0x64a3018fb3a28443}, Expect{"cinebloom", 1423, 0.35, 0x949cbec8ef1d3ce1}}) {
        m.family = family;
        const auto t0 = std::chrono::steady_clock::now();
        const otaru::MistKernel k = otaru::mist_kernel(m, px, 4256, 2848);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const uint64_t h = fnv1a64(k.k);
        std::printf("%s 4256x2848: R %d, p_s %.17g, kernel bits 0x%016llx, built in %.1f ms\n", family, k.radius, k.p_s,
                    (unsigned long long)h, ms);
        CHECK_EQ(k.radius, radius);
        CHECK(std::abs(k.p_s - ps) <= 1e-15 * ps);
        CHECK_EQ(k.k.size(), size_t(2 * radius + 1) * size_t(2 * radius + 1) * 3);
        if (kRecordedHere) CHECK_EQ(h, bits);
    }
    otaru::MistSettings off = m, zero_strength = m, zero_scale = m;
    off.active = false;
    zero_strength.strength = 0;
    zero_scale.spatial_scale = 0;
    for (const auto& s : {off, zero_strength, zero_scale}) {
        const otaru::MistKernel k = otaru::mist_kernel(s, px, 96, 160);
        CHECK(k.radius == 0 && k.p_s == 0 && k.k.empty());
    }
}

// Mist's kernel-spectrum cache on a 160x96 image (smooth gradients and a bright spot). A call "built" when its profile
// has an fft_kernel scope (kernel upload, padding, FFT); a cache hit records exactly the two image pads, allocates
// nothing and gives the bits of the call that built the entry.
void cache() {
    const int w = 160, h = 96;
    std::vector<float> img(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool spot = std::abs(x - w / 3) <= 2 && std::abs(y - h / 2) <= 2;
            float* p = &img[(size_t(y) * w + size_t(x)) * 3];
            p[0] = spot ? 20.0f : 0.05f + 0.4f * float(x) / w;
            p[1] = spot ? 20.0f : 0.05f + 0.4f * float(y) / h;
            p[2] = spot ? 20.0f : 0.05f + 0.2f * float(x + y) / float(w + h);
        }
    otaru::MistSettings cam, print, cam2, off;
    cam.active = print.active = true;
    print.family = "glimmerglass";   // at 200 um: R 26 (cam: 47, capped), so another grid
    print.halo_warmth = 0.5;
    cam2 = cam;
    cam2.strength = 0.6;
    const double px_cam = 35000.0 / 4256, px_print = 200;
    Context ctx(true);
    ctx.set_profiling(true);
    {
        const size_t bytes = img.size() * sizeof(float);
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        otaru::Mist mist(ctx);
        struct Run {
            std::vector<float> out;
            bool built;
            int pads, records;
            uint64_t allocations, submits;
        };
        const auto run = [&](const char* name, const otaru::MistSettings& m, double px, int rw, int rh) {
            std::memcpy(stage.data(), img.data(), bytes);
            otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
            ctx.take_profile();
            const uint64_t a0 = ctx.counters().allocations, s0 = ctx.counters().submits;
            mist.apply(buf, rw, rh, m, px);
            Run r{{}, false, 0, 0, ctx.counters().allocations - a0, ctx.counters().submits - s0};
            for (const auto& rec : ctx.take_profile()) {
                r.built = r.built || rec.label.find("fft_kernel") != std::string::npos;
                r.pads += rec.label.ends_with("/mist_pad");
                ++r.records;
            }
            otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
            const auto* o = static_cast<const float*>(stage.data());
            r.out.assign(o, o + img.size());
            std::printf("cache %-24s %dx%d: built %d, pads %d, allocations %llu, submits %llu\n", name, rw, rh,
                        int(r.built), r.pads, (unsigned long long)r.allocations, (unsigned long long)r.submits);
            return r;
        };
        const Run c1 = run("camera", cam, px_cam, w, h);
        CHECK(c1.built && c1.pads == 5 && c1.out != img);
        const Run c2 = run("camera again", cam, px_cam, w, h);
        CHECK(!c2.built && c2.pads == 2 && c2.allocations == 0 && c2.out == c1.out);
        CHECK(otaru::kMac || c2.submits == uint64_t(1));   // (a profiled Mac submits every command) flush: a full-size (scale 1) apply ends with its own submit (P23b-R4)
        const Run p1 = run("print", print, px_print, w, h);
        CHECK(p1.built && p1.out != c1.out);
        for (int lap = 0; lap < 2; ++lap) {   // two entries: camera and print alternate without a rebuild
            const Run c = run("camera (alternating)", cam, px_cam, w, h);
            CHECK(!c.built && c.pads == 2 && c.allocations == 0 && c.out == c1.out);
            const Run p = run("print (alternating)", print, px_print, w, h);
            CHECK(!p.built && p.pads == 2 && p.allocations == 0 && p.out == p1.out);
        }
        const Run s = run("camera strength 0.6", cam2, px_cam, w, h);   // new settings: built, camera (LRU) dropped
        CHECK(s.built && s.out != c1.out);
        const Run c3 = run("camera (dropped)", cam, px_cam, w, h);
        CHECK(c3.built && c3.out == c1.out);
        CHECK(run("camera 96x160", cam, px_cam, h, w).built);   // a new size builds
        const Run o = run("off", off, px_cam, w, h);
        CHECK(!o.built && o.records == 0 && o.allocations == 0 && o.out == img);
        {   // active -> off -> active (P8-R31): the off call records nothing and allocates nothing but frees the slot's
            // spectra (the "off" above freed them too), so each active call after one builds again, with the same bits
            const Run a1 = run("camera before off", cam, px_cam, w, h);
            const Run o2 = run("off between", off, px_cam, w, h);
            const Run a2 = run("camera after off", cam, px_cam, w, h);
            CHECK(a1.built && a1.out == c1.out);
            CHECK(o2.records == 0 && o2.allocations == 0 && o2.out == img);
            CHECK(a2.built && a2.pads == 5 && a2.out == c1.out);
        }
        bool threw = false;
        try {
            mist.apply(buf, w + 1, h, cam, px_cam);   // the buffer holds fewer than H*W*3 floats
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// P8-R31 (A, per slot) on a 2400x2400 image at 8 um: CineBloom's R is 1199 (capped), its grid 4800 x 4800, 66.0 MiB of
// spectra (one quadrant, 3 x 2401 x 2401 float32, P23b-R2; strengths 0.5, 0.6, 0.75: three keys of that size; the
// buffer's contents do not matter here).
// - keep_two, one slot: two such entries are not kept together (2 x 66.0 MiB > 128), so 0.5 is built again after 0.6,
//   and the newest stays. The first apply grows the live Device bytes by at most the quadrant spectra and mist_bytes'
//   grid (+ 1 MiB of twiddle tables): 2400 rows of 4800 and one band.
// - slots, as a render with both mists: 0.5 in slot 0 (camera), 0.6 in slot 1 (enlarger) both stay, so the second
//   render builds nothing. A new key in slot 0 (0.75) drops slot 0's old entry only: slot 1 builds nothing, slot 0's 0.5
//   builds again. Slot 1 inactive frees slot 1's entry, slot 0's stays. The same key in the other slot is the same entry.
void keep_two() {
    Context ctx(true);
    ctx.set_profiling(true);
    {
        const int w = 2400, h = 2400;
        Buffer buf(ctx, VkDeviceSize(w) * VkDeviceSize(h) * 3 * sizeof(float), Memory::Device);
        otaru::MistSettings a, off;
        a.active = true;
        a.family = "cinebloom";
        otaru::MistSettings b = a, c = a;
        b.strength = 0.6;
        c.strength = 0.75;
        const auto runner = [&](otaru::Mist& mist, const char* test) {
            return [&mist, &ctx, &buf, test](const char* name, const otaru::MistSettings& m, int slot) {
                ctx.take_profile();
                mist.apply(buf, w, h, m, 8.0, slot);
                bool any = false;
                for (const auto& rec : ctx.take_profile()) any = any || rec.label.find("fft_kernel") != std::string::npos;
                std::printf("%s %-24s slot %d: built %d\n", test, name, slot, int(any));
                return any;
            };
        };
        {
            otaru::Mist mist(ctx);
            const auto built = runner(mist, "keep_two");
            const uint64_t before = ctx.counters().device_bytes;
            CHECK(built("strength 0.5", a, 0));
            const uint64_t grid = otaru::mist_bytes(a, 8.0, w, h, mist.line_max()).grid, grown = ctx.counters().device_bytes - before;
            CHECK(grid <= 2400ull * 4800 * 8 + 2 * otaru::Fft2d::kBand);
            const uint64_t limit = 12ull * 2401 * 2401 + grid + (uint64_t(1) << 20);
            std::printf("keep_two first apply: device bytes +%llu (limit %llu: spectra, grid, band, FFT scratch)\n",
                        (unsigned long long)grown, (unsigned long long)limit);
            CHECK(grown <= limit);
            CHECK(built("strength 0.6", b, 0));
            CHECK(built("strength 0.5", a, 0));   // dropped when 0.6 came
            CHECK(!built("again", a, 0));
        }
        {
            otaru::Mist mist(ctx);
            const auto built = runner(mist, "slots");
            CHECK(built("render 1 camera 0.5", a, 0));
            CHECK(built("render 1 enlarger 0.6", b, 1));
            CHECK(!built("render 2 camera 0.5", a, 0));
            CHECK(!built("render 2 enlarger 0.6", b, 1));
            CHECK(built("camera 0.75", c, 0));
            CHECK(!built("enlarger 0.6 kept", b, 1));
            CHECK(built("camera 0.5 dropped", a, 0));
            CHECK(!built("enlarger off", off, 1));
            CHECK(!built("camera 0.5 kept", a, 0));
            CHECK(built("enlarger 0.6 freed", b, 1));
            CHECK(!built("enlarger 0.5 shared", a, 1));
        }
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// Plan 23 task 3 (P23-R2): the drag approximation (Mist::apply scale 2) on scene(1024, 683) at 35000 / 1024 um (35 mm over
// 1024 px), the four families at their default settings.
// - scale1_same: scale 1's output hash per family: recorded before the scale was added (Step 0, 461fcce), re-recorded
//   once in plan 23 task 4 (the shared-memory FFT changes every mist render's last bits, P23-R8) and once in plan 23b
//   task 1 (the quadrant spectra, P23b-R6).
// - drag_scale: the blur's share (out - (1 - p_s) img) of scale 2 against scale 1's: mean |d| / mean |exact| and the 99th
//   percentile of |d| / mean |exact|, each at most its limit (the first measured value x 1.5, ledger Task 3); a BW image
//   (equal lanes, one_lane) keeps its three lanes equal bit for bit.
// - drag_cache_both: scale 2, scale 1, scale 2 on one Mist: the third builds nothing (the small and the full spectra are
//   both kept) and submits nothing (P23b-R4). A scale below 1 throws std::invalid_argument.
void drag() {
    const int w = 1024, h = 683;
    const double px = 35000.0 / 1024;
    const std::vector<float> img = scene(w, h);
    std::vector<float> bw = img;   // equal lanes: channel 0 in all three
    for (size_t k = 0; k < bw.size(); k += 3) bw[k + 1] = bw[k + 2] = bw[k];
    const size_t bytes = img.size() * sizeof(float);
    Context ctx(true);
    ctx.set_profiling(true);
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        otaru::Mist mist(ctx);
        bool built = false;
        uint64_t submits = 0;
        const auto run = [&](const otaru::MistSettings& m, const std::vector<float>& in, int scale, bool one_lane = false) {
            std::memcpy(stage.data(), in.data(), bytes);
            otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
            ctx.take_profile();
            const uint64_t s0 = ctx.counters().submits;
            mist.apply(buf, w, h, m, px, 0, one_lane, scale);
            submits = ctx.counters().submits - s0;
            built = false;
            for (const auto& rec : ctx.take_profile()) built = built || rec.label.find("fft_kernel") != std::string::npos;
            otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
            const auto* o = static_cast<const float*>(stage.data());
            return std::vector<float>(o, o + in.size());
        };
        struct Expect {
            const char* family;
            uint64_t scale1;     // Step 0, re-recorded in plan 23 task 4 and plan 23b task 1
            double mean, p99;    // drag_scale limits: first measured x 1.5 (measured 1.58e-2 / 7.33e-2, 1.66e-2 / 1.59e-1,
                                 // 4.27e-2 / 2.73e-1, 5.61e-2 / 3.27e-1; ledger Task 3)
        };
        for (const auto& [family, scale1, mean_tol, p99_tol] :
             {Expect{"glimmerglass", 0xcd520cb215046e36, 0.0237, 0.110}, Expect{"black_pro_mist", 0x717b58ae82782533, 0.0249, 0.238},
              Expect{"pro_mist", 0x5d7c5210c376e5cf, 0.0641, 0.410}, Expect{"cinebloom", 0x8b458ef0905593e4, 0.0842, 0.491}}) {
            otaru::MistSettings m;
            m.active = true;
            m.family = family;
            const std::vector<float> exact = run(m, img, 1);
            const uint64_t h1 = ::fnv1a64(exact);
            std::printf("scale1_same %-14s hash 0x%016llx (want 0x%016llx)\n", family, (unsigned long long)h1,
                        (unsigned long long)scale1);
            if (kRecordedHere) CHECK_EQ(h1, scale1);
            const std::vector<float> lite = run(m, img, 2);
            const double keep = 1.0 - otaru::mist_kernel(m, px, w, h).p_s;
            std::vector<double> d(img.size());
            double sum_d = 0, sum_e = 0;
            for (size_t k = 0; k < img.size(); ++k) {
                d[k] = std::abs(double(lite[k]) - double(exact[k]));
                sum_d += d[k];
                sum_e += std::abs(double(exact[k]) - keep * double(img[k]));
            }
            std::sort(d.begin(), d.end());
            const double me = sum_e / double(img.size()), mean = sum_d / double(img.size()) / me,
                         p99 = d[size_t(0.99 * double(d.size() - 1))] / me;
            std::printf("drag_scale %-14s mean |d| / mean |exact| %.4e (limit %.4e), p99 |d| / mean |exact| %.4e (limit %.4e)\n",
                        family, mean, mean_tol, p99, p99_tol);
            CHECK(mean > 0 && mean <= mean_tol && p99 <= p99_tol);   // > 0: an ignored scale (d = 0) is red too
            const std::vector<float> lanes = run(m, bw, 2, true);
            bool equal = true;
            for (size_t k = 0; k < lanes.size(); k += 3) equal = equal && lanes[k] == lanes[k + 1] && lanes[k] == lanes[k + 2];
            std::printf("drag_scale %-14s one_lane lanes equal %d\n", family, int(equal));
            CHECK(equal && lanes != bw);
        }
        otaru::MistSettings m;
        m.active = true;
        const std::vector<float> s2 = run(m, img, 2);
        const bool b1 = built;
        const std::vector<float> s1 = run(m, img, 1);
        const bool b2 = built;
        const std::vector<float> again = run(m, img, 2);
        std::printf("drag_cache_both built: scale 2 %d, scale 1 %d, scale 2 again %d (submits %llu)\n", int(b1), int(b2),
                    int(built), (unsigned long long)submits);
        CHECK(b1 && b2 && !built && again == s2 && s1 != s2);
        CHECK(otaru::kMac || submits == uint64_t(0));   // flush: a cached drag frame (scale 2) adds no submit of its own (P23b-R4)
        bool threw = false;
        try {
            mist.apply(buf, w, h, m, px, 0, false, 0);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// P23b-R3: Mist::release_grid on scene(160, 96) with the camera mist (R 47, capped): it frees exactly mist_bytes'
// grid (the image's rows, the band and the FFT's scratch), and the next apply allocates them again (allocations >= 2) with the same bits.
void release() {
    const int w = 160, h = 96;
    const double px = 35000.0 / 4256;
    otaru::MistSettings m;
    m.active = true;
    const std::vector<float> img = scene(w, h);
    const size_t bytes = img.size() * sizeof(float);
    Context ctx(true);
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        otaru::Mist mist(ctx);
        const uint64_t grid = otaru::mist_bytes(m, px, w, h, mist.line_max()).grid;
        const auto run = [&] {
            std::memcpy(stage.data(), img.data(), bytes);
            otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
            mist.apply(buf, w, h, m, px);
            otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
            const auto* o = static_cast<const float*>(stage.data());
            return std::vector<float>(o, o + img.size());
        };
        const std::vector<float> first = run();
        const uint64_t b1 = ctx.counters().device_bytes;
        mist.release_grid();
        const uint64_t freed = b1 - ctx.counters().device_bytes, a0 = ctx.counters().allocations;
        const std::vector<float> again = run();
        const uint64_t allocs = ctx.counters().allocations - a0;
        std::printf("release grid: freed %llu (want %llu), apply again: allocations %llu, same bits %d\n",
                    (unsigned long long)freed, (unsigned long long)grid, (unsigned long long)allocs, int(again == first));
        CHECK_EQ(freed, grid);
        CHECK(again == first && first != img && allocs >= 2);
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// Plan 31 task 8: apply with lean on scene(160, 96), the camera in slot 0 and the print in slot 1. The spectra are Host memory (built there, or
// moved there from the card), nothing of them stays on the card, and the bits are the usual ones; an apply without lean has them on the card again.
void lean() {
    const int w = 160, h = 96;
    const double px = 35000.0 / 4256;
    otaru::MistSettings cam, print;
    cam.active = print.active = true;
    print.family = "glimmerglass";
    const uint64_t sc = otaru::mist_bytes(cam, px, w, h).spectra, sp = otaru::mist_bytes(print, px, w, h).spectra;
    CHECK(sc > 0 && sp > 0 && otaru::mist_bytes({}, px, w, h).grid == 0);
    const std::vector<float> img = scene(w, h);
    const size_t bytes = img.size() * sizeof(float);
    Context ctx(true);
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        const auto run = [&](otaru::Mist& mist, const otaru::MistSettings& m, int slot, bool lean, bool one_lane = false) {
            std::memcpy(stage.data(), img.data(), bytes);
            otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
            mist.apply(buf, w, h, m, px, slot, one_lane, 1, lean);
            otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
            const auto* o = static_cast<const float*>(stage.data());
            return std::vector<float>(o, o + img.size());
        };
        otaru::Mist mist(ctx), built(ctx);
        const uint64_t host = ctx.counters().host_bytes;
        const bool two = ctx.host_room(sc + sp);   // a Mac has one memory: nothing to move
        const auto held = [&](const otaru::Mist& m, uint64_t on_host, uint64_t on_card) {
            const uint64_t now_host = ctx.counters().host_bytes - host, card = m.on_card().spectra;
            std::printf("lean: %llu B in system memory (want %llu), %llu B of the mist on the card (want %llu)\n", (unsigned long long)now_host,
                        (unsigned long long)on_host, (unsigned long long)card, (unsigned long long)on_card);
            return now_host == on_host && card == on_card;
        };
        const std::vector<float> c = run(mist, cam, 0, false), p = run(mist, print, 1, false);
        mist.release_grid();
        CHECK(c != img && p != img && c != p && held(mist, 0, sc + sp));
        CHECK(run(mist, cam, 0, true) == c);   // moved
        CHECK(run(mist, print, 1, true) == p);
        mist.release_grid();
        CHECK((two ? held(mist, sc + sp, 0) : held(mist, 0, sc + sp)));
        CHECK(run(mist, cam, 0, true) == c);   // read where they are
        CHECK(run(mist, cam, 0, false) == c && run(mist, print, 1, false) == p);
        mist.release_grid();
        CHECK(held(mist, 0, sc + sp));   // back
        CHECK(run(built, cam, 0, true) == c && run(built, print, 1, true) == p);
        built.release_grid();
        CHECK((two ? held(built, sc + sp, 0) : held(built, 0, sc + sp)));
        // a BW picture (one lane)
        otaru::Mist bw(ctx), bw_lean(ctx);
        const std::vector<float> one = run(bw, cam, 0, false, true);
        CHECK(one != c && run(bw_lean, cam, 0, true, true) == one && run(bw, cam, 0, true, true) == one);
        // no room in system memory, or a Host Buffer that fails though Windows said yes: the spectra stay on the card, or are made there
        for (const bool refused : {true, false}) {
            otaru::Mist made(ctx), moved(ctx);
            CHECK(run(moved, cam, 0, false) == c);
            if (refused) ctx.faults_for_test().no_host_room = true;
            else ctx.faults_for_test().host_max = sc - 1;
            bool same = false;
            try {
                same = run(made, cam, 0, true) == c && run(moved, cam, 0, true) == c;
            } catch (const std::exception& e) {
                std::printf("lean: threw %s\n", e.what());
            }
            ctx.faults_for_test() = {};
            std::printf("lean: %s: same bits %d, on the card %llu and %llu B\n", refused ? "no room" : "a failed allocation", int(same),
                        (unsigned long long)made.on_card().spectra, (unsigned long long)moved.on_card().spectra);
            CHECK(same && made.on_card().spectra == sc && moved.on_card().spectra == sc);
        }
        // whichever submit fails - the spectra built, moved to system memory, or moved back - the next apply gives the usual bits
        for (int way = 0; way < 4; ++way) {   // 0: built on the card, 1: built in system memory, 2: moved there, 3: moved back
            int wrong = 0, silent = 0, n = 1;
            for (;; ++n) {
                otaru::Mist m(ctx);
                if (way > 1) run(m, cam, 0, way == 3);
                ctx.faults_for_test().submit = n;
                bool threw = false;
                try {
                    run(m, cam, 0, way == 1 || way == 2);
                } catch (const std::exception&) {
                    threw = true;
                }
                const bool failed = ctx.faults_for_test().submit == 0;
                ctx.faults_for_test() = {};
                if (!failed) break;
                silent += !threw;
                wrong += run(m, cam, 0, way == 1 || way == 2) != c;
            }
            std::printf("lean: a failed submit, way %d: %d submits, %d silent, %d wrong pictures after it\n", way, n - 1, silent, wrong);
            CHECK(n > 1 && silent == 0 && wrong == 0);
        }
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// P23b-R10: Mist::apply keeps usage + need + 512 MiB within the budget (VK_EXT_memory_budget; "skipped" without it) on
// scene(160, 96) with the cache() settings (camera R 47, capped; print R 26; cam2 the camera at strength 0.6).
// - short_fails: after release_grid, a limit of usage + 1 MiB: the cached camera's apply throws GpuMemoryShort with no
//   allocation (device bytes and allocations unchanged) and the buffer as it was.
// - drops_cache: camera in slot 0, print in slot 1 (D = their quadrant spectra, 12 (nx/2 + 1)(ny/2 + 1) each), then
//   release_grid, U = usage, N = cam2's spectra + mist_bytes' grid; a limit of U + N + 512 MiB - D / 2 fits only once
//   both cached entries are freed: cam2 (slot 0) succeeds with the bits of a fresh Mist without a limit, and print
//   (slot 1) is built again (allocates).
// - limit_off: limit_budget_for_test(0), then the camera's apply succeeds with the first output.
// - grows: print in slot 0 leaves its smaller buffers (mist_bytes' grid, G0), U = usage, then the camera in slot 1 under a
//   limit of U + its spectra + G1 - G0 + 512 MiB + G0 / 2: only the growth counts (the smaller ones are freed first), so
//   it succeeds with the bits of a fresh Mist; counting G1 would be over by G0 / 2 and throw.
void budget() {
    const int w = 160, h = 96;
    const double px_cam = 35000.0 / 4256, px_print = 200;
    otaru::MistSettings cam, print, cam2;
    cam.active = print.active = true;
    print.family = "glimmerglass";
    print.halo_warmth = 0.5;
    cam2 = cam;
    cam2.strength = 0.6;
    const std::vector<float> img = scene(w, h);
    const size_t bytes = img.size() * sizeof(float);
    constexpr uint64_t kMiB = uint64_t(1) << 20, kHead = 512 * kMiB;
    Context ctx(true);
    uint64_t usage = 0, total = 0;
    if (!ctx.memory_budget(usage, total)) {
        std::printf("budget: skipped (no VK_EXT_memory_budget)\n");
        return;
    }
    std::printf("budget: usage %llu, budget %llu\n", (unsigned long long)usage, (unsigned long long)total);
    const auto now = [&] {
        uint64_t u = 0, b = 0;
        ctx.memory_budget(u, b);
        return u;
    };
    const auto spectra = [&](const otaru::MistSettings& m, double px) {   // the quadrant spectra's bytes
        const int r = otaru::mist_kernel(m, px, w, h).radius;
        const uint64_t nx = uint64_t(otaru::fft_size(w + 2 * r)), ny = uint64_t(otaru::fft_size(h + 2 * r));
        return 12 * (nx / 2 + 1) * (ny / 2 + 1);
    };
    const int line = otaru::Mist(ctx).line_max();
    const auto grid = [&](const otaru::MistSettings& m, double px) { return otaru::mist_bytes(m, px, w, h, line).grid; };
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        const auto load = [&] {
            std::memcpy(stage.data(), img.data(), bytes);
            otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
        };
        const auto read = [&] {
            otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
            const auto* o = static_cast<const float*>(stage.data());
            return std::vector<float>(o, o + img.size());
        };
        {   // short_fails, then limit_off
            otaru::Mist mist(ctx);
            load();
            mist.apply(buf, w, h, cam, px_cam);
            const std::vector<float> first = read();
            mist.release_grid();
            ctx.limit_budget_for_test(now() + kMiB);
            load();
            const uint64_t d0 = ctx.counters().device_bytes, a0 = ctx.counters().allocations;
            bool threw = false;
            try {
                mist.apply(buf, w, h, cam, px_cam);
            } catch (const otaru::gpu::GpuMemoryShort& e) {
                threw = true;
                std::printf("budget short_fails: %s\n", e.what());
            }
            const uint64_t d1 = ctx.counters().device_bytes, allocs = ctx.counters().allocations - a0;
            const std::vector<float> out = read();
            std::printf("budget short_fails: threw %d, device bytes %llu -> %llu, allocations %llu, buffer unchanged %d\n",
                        int(threw), (unsigned long long)d0, (unsigned long long)d1, (unsigned long long)allocs,
                        int(out == img));
            CHECK(threw && d1 == d0 && allocs == 0 && out == img);
            ctx.limit_budget_for_test(0);
            load();
            mist.apply(buf, w, h, cam, px_cam);
            const bool same = read() == first;
            std::printf("budget limit_off: same as the first output %d\n", int(same));
            CHECK(same && first != img);
        }
        std::vector<float> want;
        {
            otaru::Mist fresh(ctx);
            load();
            fresh.apply(buf, w, h, cam2, px_cam);
            want = read();
        }
        {   // drops_cache
            otaru::Mist mist(ctx);
            load();
            mist.apply(buf, w, h, cam, px_cam, 0);
            load();
            mist.apply(buf, w, h, print, px_print, 1);
            const uint64_t d = spectra(cam, px_cam) + spectra(print, px_print);
            mist.release_grid();
            const uint64_t u = now(), n = spectra(cam2, px_cam) + grid(cam2, px_cam), limit = u + n + kHead - d / 2;
            ctx.limit_budget_for_test(limit);
            load();
            bool threw = false;
            try {
                mist.apply(buf, w, h, cam2, px_cam, 0);
            } catch (const otaru::gpu::GpuMemoryShort& e) {
                threw = true;
                std::printf("budget drops_cache: %s\n", e.what());
            }
            const std::vector<float> out = read();
            ctx.limit_budget_for_test(0);
            load();
            const uint64_t a0 = ctx.counters().allocations;
            mist.apply(buf, w, h, print, px_print, 1);
            const uint64_t allocs = ctx.counters().allocations - a0;
            std::printf("budget drops_cache: D %llu, U %llu, N %llu, limit %llu: threw %d, bits of a fresh Mist %d, "
                        "print again allocations %llu\n",
                        (unsigned long long)d, (unsigned long long)u, (unsigned long long)n, (unsigned long long)limit,
                        int(threw), int(out == want), (unsigned long long)allocs);
            CHECK(!threw && out == want && want != img && allocs > 0);
        }
        std::vector<float> want_cam;
        {
            otaru::Mist fresh(ctx);
            load();
            fresh.apply(buf, w, h, cam, px_cam, 1);
            want_cam = read();
        }
        {   // grows
            otaru::Mist mist(ctx);
            load();
            mist.apply(buf, w, h, print, px_print, 0);
            const uint64_t g0 = grid(print, px_print), g1 = grid(cam, px_cam);
            CHECK(g0 < g1);
            const uint64_t u = now(), n = spectra(cam, px_cam) + g1 - g0, limit = u + n + kHead + g0 / 2;
            ctx.limit_budget_for_test(limit);
            load();
            bool threw = false;
            try {
                mist.apply(buf, w, h, cam, px_cam, 1);
            } catch (const otaru::gpu::GpuMemoryShort& e) {
                threw = true;
                std::printf("budget grows: %s\n", e.what());
            }
            ctx.limit_budget_for_test(0);
            const std::vector<float> out = read();
            std::printf("budget grows: grid %llu -> %llu, U %llu, N %llu, limit %llu: threw %d, bits of a fresh Mist %d\n",
                        (unsigned long long)g0, (unsigned long long)g1, (unsigned long long)u, (unsigned long long)n,
                        (unsigned long long)limit, int(threw), int(out == want_cam));
            CHECK(!threw && out == want_cam && want_cam != img);
        }
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// The columns a band at a time: 2500x2100 at 8 um, CineBloom (R 1049, capped): a 4608 x 4320 FFT whose 2305 pairs of
// columns take three bands. The image is 0 but for six points, two a channel (inside, at a corner, near an edge), so the
// reflect-padded convolution is a short sum in double: the blur's share of every 7th column and row but the points
// against it, max |d| <= 5e-5 of the largest (the oracle units' tolerance).
void bands() {
    const int w = 2500, h = 2100;
    otaru::MistSettings m;
    m.active = true;
    m.family = "cinebloom";
    const otaru::MistKernel k = otaru::mist_kernel(m, 8.0, w, h);
    const int r = k.radius, ny = otaru::fft_size(h + 2 * r), nx = otaru::fft_size(w + 2 * r);
    CHECK(otaru::Fft2d::band_rows(ny) < nx / 2);   // three bands
    struct Point { int y, x, c; };
    const Point points[] = {{1001, 1203, 0}, {0, 0, 0}, {40, 2400, 1}, {1500, 300, 1}, {2099, 2499, 2}, {700, 5, 2}};
    std::vector<float> img(size_t(w) * size_t(h) * 3);
    for (const Point& p : points) img[(size_t(p.y) * w + p.x) * 3 + p.c] = 1.0f;
    const size_t bytes = img.size() * sizeof(float);
    Context ctx(true);
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        std::memcpy(stage.data(), img.data(), bytes);
        otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
        otaru::Mist mist(ctx);
        mist.apply(buf, w, h, m, 8.0);
        otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
        const auto* out = static_cast<const float*>(stage.data());
        double worst = 0, peak = 0;
        for (int y = 0; y < h; y += 7)
            for (int x = 0; x < w; x += 7)
                for (int c = 0; c < 3; ++c) {
                    const size_t at = (size_t(y) * w + x) * 3 + c;
                    if (img[at] != 0) continue;
                    double want = 0;
                    for (const Point& p : points) {
                        if (p.c != c) continue;
                        // the point and its reflections (once where it is its own), as far as the kernel reaches
                        const int ys[] = {p.y, -p.y, 2 * (h - 1) - p.y}, xs[] = {p.x, -p.x, 2 * (w - 1) - p.x};
                        for (int i = 0; i < 3; ++i)
                            for (int j = 0; j < 3; ++j) {
                                const int dy = y - ys[i], dx = x - xs[j];
                                if ((i && ys[i] == p.y) || (j && xs[j] == p.x) || std::abs(dy) > r || std::abs(dx) > r) continue;
                                want += k.p_s * k.k[(size_t(dy + r) * size_t(2 * r + 1) + size_t(dx + r)) * 3 + c];
                            }
                    }
                    worst = std::max(worst, std::isfinite(out[at]) ? std::abs(out[at] - want) : INFINITY);
                    peak = std::max(peak, want);
                }
        std::printf("bands %dx%d R %d FFT %d x %d: max |d| %.3e = %.3e of max %.3e\n", w, h, r, nx, ny, worst, worst / peak, peak);
        CHECK(peak > 0 && worst <= 5e-5 * peak);
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// P23b-R2 on odd axes: scene(256, 112) at 35000 / 4256 um, black_pro_mist (R 55, capped): a 375 x 225 grid, both odd,
// where kx' = min(kx, nx - kx) and ky' = min(ky, ny - ky) have no Nyquist cell. Scale 1's output hash: recorded from the
// full-spectra engine before the quadrant, re-recorded once in plan 23b task 1 (P23b-R6: the spectra are not bitwise
// even, so the last bits move; old / new max |d| 4.95e-8 of max |old|). With a path (test_mist quarter_odd <file>) the
// output floats are also written there as they are, for that one old / new comparison.
void quarter_odd(const char* out_path = nullptr) {
    const int w = 256, h = 112;
    const double px = 35000.0 / 4256;
    otaru::MistSettings m;
    m.active = true;
    const int r = otaru::mist_kernel(m, px, w, h).radius, nx = otaru::fft_size(w + 2 * r), ny = otaru::fft_size(h + 2 * r);
    CHECK(nx % 2 && ny % 2);
    const std::vector<float> img = scene(w, h);
    const size_t bytes = img.size() * sizeof(float);
    Context ctx(true);
    {
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        std::memcpy(stage.data(), img.data(), bytes);
        otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
        otaru::Mist mist(ctx);
        mist.apply(buf, w, h, m, px);
        otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
        const auto* o = static_cast<const float*>(stage.data());
        const std::vector<float> out(o, o + img.size());
        const uint64_t hash = ::fnv1a64(out), want = 0x70fda3b98bbd0dda;   // full spectra: 0x47f0d755c078e359
        std::printf("quarter_odd %dx%d R %d grid %d x %d: hash 0x%016llx (want 0x%016llx)\n", w, h, r, nx, ny,
                    (unsigned long long)hash, (unsigned long long)want);
        if (kRecordedHere) CHECK_EQ(hash, want);
        if (out_path) {
            std::ofstream f(out_path, std::ios::binary);
            f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(bytes));
            CHECK(f.good());
        }
    }
    CHECK_EQ(ctx.validation_errors(), 0u);
}

// The <kind>_<n> folders of root by n (exact kind: mist_<n> does not take mist_kernel_<n>).
std::map<int, fs::path> unit_dirs(const fs::path& root, const std::string& kind) {
    std::map<int, fs::path> dirs;
    const std::string prefix = kind + "_";
    for (const auto& e : fs::directory_iterator(root)) {
        const auto u8 = e.path().filename().u8string();
        const std::string name(u8.begin(), u8.end());
        if (!e.is_directory() || name.size() <= prefix.size() || name.rfind(prefix, 0) != 0) continue;
        const std::string num = name.substr(prefix.size());
        if (std::all_of(num.begin(), num.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
            dirs[std::stoi(num)] = e.path();
    }
    CHECK(!dirs.empty());
    return dirs;
}

nlohmann::json read_json(const fs::path& p) {
    std::ifstream f(p);
    return nlohmann::json::parse(f);
}

otaru::MistSettings mist_settings(const nlohmann::json& j) {
    otaru::MistSettings m;
    m.active = j.at("active").get<bool>();
    m.family = j.at("family").get<std::string>();
    m.strength = j.at("strength").get<double>();
    m.spatial_scale = j.at("spatial_scale").get<double>();
    m.halo_warmth = j.at("halo_warmth").get<double>();
    return m;
}

// Prints max |ours - ref| of a w-wide H x W x 3 array relative to max |ref|, with its (y, x, c), both values and the
// non-finite count of ours; checks it against rel_tol.
template <class T>
void compare(const std::string& label, const std::vector<T>& ours, const std::vector<double>& ref, int w, double rel_tol) {
    CHECK_EQ(ours.size(), ref.size());
    if (ours.size() != ref.size() || ref.empty()) return;
    double worst = -1, peak = 0;
    size_t at = 0, nonfinite = 0;
    for (size_t k = 0; k < ref.size(); ++k) {
        if (!std::isfinite(double(ours[k]))) ++nonfinite;
        const double d = std::abs(double(ours[k]) - ref[k]);
        if (!std::isnan(worst) && !(d <= worst)) {   // a NaN difference sticks as the worst
            worst = d;
            at = k;
        }
        peak = std::max(peak, std::abs(ref[k]));
    }
    std::printf("%s: max |d| = %.3e = %.3e of max |ref| %.6g (tol %.0e) at (y, x, c) = (%zu, %zu, %zu) ours %.17g "
                "ref %.17g; non-finite %zu\n",
                label.c_str(), worst, worst / peak, peak, rel_tol, at / 3 / size_t(w), at / 3 % size_t(w), at % 3,
                double(ours[at]), ref[at], nonfinite);
    CHECK_EQ(nonfinite, size_t(0));
    CHECK(worst <= rel_tol * peak);
}

std::string describe(const std::string& unit, const nlohmann::json& j, int w, int h) {
    char buf[200];
    std::snprintf(buf, sizeof buf, " %s %dx%d strength %g scale %g warmth %g", j.at("family").get<std::string>().c_str(),
                  w, h, j.at("strength").get<double>(), j.at("spatial_scale").get<double>(),
                  j.at("halo_warmth").get<double>());
    return unit + buf;
}

void kernel_units(const fs::path& root) {
    for (const auto& [num, dir] : unit_dirs(root, "mist_kernel")) {
        const auto j = read_json(dir / "params.json");
        const auto ref = otaru::read_npy(dir / "ref.npy");
        const int h = j.at("shape")[0].get<int>(), w = j.at("shape")[1].get<int>(), r = j.at("R").get<int>();
        const double ps = j.at("p_s").get<double>();
        const auto t0 = std::chrono::steady_clock::now();
        const otaru::MistKernel k = otaru::mist_kernel(mist_settings(j), j.at("pixel_size_um").get<double>(), w, h);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const std::string name = describe("mist_kernel_" + std::to_string(num), j, w, h);
        std::printf("%s: R ours %d ref %d, p_s ours %.17g ref %.17g (relative |d| %.3e), built in %.1f ms\n",
                    name.c_str(), k.radius, r, k.p_s, ps, std::abs(k.p_s - ps) / ps, ms);
        CHECK_EQ(k.radius, r);
        CHECK(std::abs(k.p_s - ps) <= 1e-15 * ps);
        const size_t n = size_t(2 * r + 1);
        CHECK(ref.shape == std::vector<size_t>{n, n, 3});
        compare(name + " kernel", k.k, ref.data, int(n), 1e-12);
    }
}

void apply_units(Context& ctx, const fs::path& root) {
    otaru::Mist mist(ctx);
    for (const auto& [num, dir] : unit_dirs(root, "mist")) {
        const auto j = read_json(dir / "params.json");
        const auto in = otaru::read_npy(dir / "in.npy");
        const auto ref = otaru::read_npy(dir / "ref.npy");
        CHECK(in.shape.size() == 3 && in.shape[2] == 3 && ref.shape == in.shape);
        if (in.shape.size() != 3 || in.shape[2] != 3 || ref.shape != in.shape) continue;
        const int h = int(in.shape[0]), w = int(in.shape[1]);
        const otaru::MistSettings m = mist_settings(j);
        const double px = j.at("pixel_size_um").get<double>();
        const otaru::MistKernel k = otaru::mist_kernel(m, px, w, h);   // for the label's R
        const size_t bytes = in.size() * sizeof(float);
        const std::vector<float> x(in.data.begin(), in.data.end());
        Buffer stage(ctx, bytes), buf(ctx, bytes, Memory::Device);
        std::memcpy(stage.data(), x.data(), bytes);
        otaru::gpu::copy_buffer(ctx, stage, buf, bytes);
        mist.apply(buf, w, h, m, px);
        otaru::gpu::copy_buffer(ctx, buf, stage, bytes);
        const auto* o = static_cast<const float*>(stage.data());
        const std::string name = describe("mist_" + std::to_string(num), j, w, h) + " " +
                                 j.at("image").get<std::string>() + " R " + std::to_string(k.radius);
        compare(name, std::vector<float>(o, o + in.size()), ref.data, w, 5e-5);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (!((argc == 2 && mode == "basic") || (argc == 3 && (mode == "kernel" || mode == "apply")) ||
          ((argc == 2 || argc == 3) && mode == "quarter_odd"))) {
        std::cerr << "usage: test_mist basic | kernel <units_root> | apply <units_root> | quarter_odd [<out_file>]\n";
        return 1;
    }
    try {
        if (mode == "basic") {
            basic();
            cache();
            keep_two();
            drag();
            release();
            lean();
            budget();
            bands();
            quarter_odd();
        }
        else if (mode == "quarter_odd") quarter_odd(argc == 3 ? argv[2] : nullptr);
        else if (mode == "kernel") kernel_units(argv[2]);
        else {
            Context ctx(true);
            apply_units(ctx, argv[2]);   // the Mist and its buffers are destroyed before the validation check
            CHECK_EQ(ctx.validation_errors(), 0u);
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
