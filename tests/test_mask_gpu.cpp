// test_mask_gpu (mask_gpu): plan 24 task 4 (P24-R6): brush planes stamped on the GPU (MaskPlanes, mask_stamp.comp) against
// stamp_cpu (off the hard-step edge texels; also empty, erase-only and limit-radius strokes), the prefix rule's incremental
// stamping bit-identical to a bake in one go and to other dab batches, the rebake of an undo, the soft LRU cap (plane() frees
// nothing, trim() does), the plane size rule and the freed device memory. Synthetic strokes, no files.
// Block "apply" (plan 24 task 5, P24-R3..R5, R13, R14, R16): masks applied in Pipeline's encode tail (mask_part.comp, mask_blend.comp)
// on the bitexact scene and flat inputs: no masks bit for bit with no pass and no buffer, m = 0 / m = 1 against renders without
// masks and with the global edit, m against mask_value_cpu, the order of two masks against a CPU blend, hidden masks skipped, m
// fixed to S under crop / angle / turn / mirror / Transform, the original against the preview, the lens toggle, the reduced-grain
// export, a mask Tone Curve, and the 8 x 16 tree under the default plane cap equal to an uncapped one. Prints the mask_* GPU ms.
// Plan 29 task 5: a stroke covers by its largest dab (cpu_gpu_match), the prefix rule with the scratch (stroke_prefix), and the
// eraser's work a move on a painted part's edge (erase_edge_speed).
#include "check.hpp"
#include "scene.hpp"
#include "engine/baked.hpp"
#include "engine/downscale.hpp"
#include "engine/edit_layer.hpp"
#include "engine/film_marks.hpp"
#include "engine/geometry.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/mask.hpp"
#include "engine/mask_planes.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace otaru;

std::vector<float> read_plane(gpu::Context& ctx, const gpu::Buffer& b) {
    gpu::Buffer host(ctx, b.size(), gpu::Memory::Host);
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(b), host, b.size());
    std::vector<float> v(size_t(b.size() / sizeof(float)));
    std::memcpy(v.data(), host.data(), size_t(b.size()));
    return v;
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

Stroke stroke(const std::vector<Vec2>& pts, double r, double feather, double flow, double density, bool erase = false) {
    Stroke s;
    s.r = r, s.feather = feather, s.flow = flow, s.density = density, s.erase = erase;
    for (Vec2 p : pts) s.pts.push_back(pack_point(p));
    return s;
}

// n points on a wavy line from a to b
std::vector<Vec2> wave(Vec2 a, Vec2 b, int n, double amp, double turns) {
    std::vector<Vec2> v;
    for (int i = 0; i < n; ++i) {
        const double t = n == 1 ? 0 : double(i) / (n - 1);
        v.push_back({a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t + amp * std::sin(t * turns * 6.283185307179586)});
    }
    return v;
}

MaskPart brush(int id, std::vector<StrokeRef> strokes, Join j = Join::add) {
    MaskPart p;
    p.id = id;
    p.kind = PartKind::brush, p.join = j;
    p.strokes = std::move(strokes);
    return p;
}

// a fixed random walk (own LCG, the same on any library)
struct Lcg {
    uint64_t s;
    double next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return double(s >> 11) / double(1ull << 53);
    }
};

std::vector<StrokeRef> walk_strokes(int count, int points, double r) {
    Lcg g{12345};
    std::vector<StrokeRef> v;
    for (int k = 0; k < count; ++k) {
        double x = 0.1 + 0.8 * g.next(), y = 0.1 + 0.8 * g.next(), a = 6.283185307179586 * g.next();
        std::vector<Vec2> pts;
        for (int i = 0; i < points; ++i) {
            pts.push_back({x, y});
            a += (g.next() - 0.5) * 0.6;
            x = std::clamp(x + 0.002 * std::cos(a), 0.0, 1.0), y = std::clamp(y + 0.002 * std::sin(a), 0.0, 1.0);
        }
        v.emplace_back(stroke(pts, r, 50, 60 + 40 * g.next(), 100, k % 7 == 6));
    }
    return v;
}

// the five strokes of gpu_vs_cpu and rebake_same: paint, paint at density 0.5 and flow 40, erase, a hard paint, erase at 0.5
std::vector<Stroke> five() {
    return {stroke(wave({0.1, 0.3}, {0.9, 0.4}, 40, 0.08, 1.0), 0.06, 50, 100, 100),
            stroke(wave({0.2, 0.7}, {0.8, 0.2}, 30, 0.05, 2.0), 0.09, 80, 40, 50),
            stroke(wave({0.15, 0.4}, {0.7, 0.45}, 25, 0.03, 1.5), 0.04, 30, 70, 100, true),
            stroke(wave({0.5, 0.1}, {0.55, 0.9}, 35, 0.06, 1.0), 0.03, 0, 100, 100),
            stroke(wave({0.3, 0.8}, {0.9, 0.7}, 20, 0.02, 0.5), 0.1, 60, 90, 50, true)};
}

// The GPU plane of strokes on a W x H plane against stamp_cpu (mask.hpp's rule): the largest |d| off the edge texels (some dab
// with h >= 0.95 at |rho - 1| < 1e-5, rho in double) and the number of edge texels; the CPU plane's sum.
struct Diff {
    double worst = 0, sum = 0;
    size_t edge = 0;
};
Diff vs_cpu(const std::vector<float>& g, int W, int H, const std::vector<StrokeRef>& refs) {
    Plane c{W, H, std::vector<float>(size_t(W) * H, 0.f)};
    std::vector<char> edge(c.v.size(), 0);
    const double L = std::max(W, H);
    for (const StrokeRef& s : refs) {
        const std::vector<Dab> dabs = stroke_dabs(*s, double(W) / H);
        stamp_cpu(c, dabs);
        for (const Dab& d : dabs) {
            if (!(d.hard >= 0.95f)) continue;
            const double cx = d.x * L, cy = d.y * L, rt = d.r * L;
            const int i0 = int(std::clamp(std::floor(cx - rt), 0.0, W - 1.0)), i1 = int(std::clamp(std::ceil(cx + rt), 0.0, W - 1.0));
            const int j0 = int(std::clamp(std::floor(cy - rt), 0.0, H - 1.0)), j1 = int(std::clamp(std::ceil(cy + rt), 0.0, H - 1.0));
            for (int j = j0; j <= j1; ++j)
                for (int i = i0; i <= i1; ++i)
                    if (std::abs(std::hypot(i + 0.5 - cx, j + 0.5 - cy) / rt - 1) < 1e-5) edge[size_t(j) * size_t(W) + size_t(i)] = 1;
        }
    }
    Diff r;
    CHECK(g.size() == c.v.size());
    for (size_t i = 0; i < c.v.size() && i < g.size(); ++i) {
        r.sum += c.v[i];
        if (edge[i]) ++r.edge;
        else r.worst = std::max(r.worst, double(std::abs(g[i] - c.v[i])));
    }
    return r;
}

void gpu_vs_cpu(gpu::Context& ctx) {
    const int W = 640, H = 427;
    std::vector<StrokeRef> refs;
    for (const Stroke& s : five()) refs.emplace_back(s);
    MaskPlanes mp(ctx);
    const Diff d = vs_cpu(read_plane(ctx, mp.plane(brush(1, refs), W, H)), W, H, refs);
    std::printf("gpu_vs_cpu: %dx%d max |d| %.3g off %zu edge texels (mean v %.4f)\n", W, H, d.worst, d.edge,
                d.sum / (double(W) * H));
    CHECK(d.worst <= 1e-5);
    CHECK(double(d.edge) <= 1e-4 * W * H);
    CHECK(d.sum > 0);
}

// an empty list, a stroke without points, erase alone, and r at its limits 0.002 and 0.5 (soft feather), against stamp_cpu
void edge_cases(gpu::Context& ctx) {
    const int W = 96, H = 64;
    const std::vector<Vec2> line = wave({0.2, 0.4}, {0.8, 0.6}, 12, 0.05, 1.0);
    const std::vector<std::vector<StrokeRef>> cases = {
        {},
        {StrokeRef(stroke({}, 0.05, 50, 100, 100))},
        {StrokeRef(stroke(line, 0.1, 50, 100, 100, true))},
        {StrokeRef(stroke(line, 0.002, 50, 100, 100))},
        {StrokeRef(stroke(line, 0.5, 50, 80, 100))}};
    MaskPlanes mp(ctx);
    for (size_t k = 0; k < cases.size(); ++k) {
        const Diff d = vs_cpu(read_plane(ctx, mp.plane(brush(int(20 + k), cases[k]), W, H)), W, H, cases[k]);
        std::printf("edge_cases %zu: max |d| %.3g, edge texels %zu, sum %.4f\n", k, d.worst, d.edge, d.sum);
        CHECK(d.worst <= 1e-5);
        CHECK(d.edge == 0);
        if (k < 3) CHECK(d.sum == 0);
        if (k == 4) CHECK(d.sum > 0);
    }
}

void rebake_same(gpu::Context& ctx) {
    const int W = 1200, H = 800;
    const double aspect = double(W) / H;
    const std::vector<Stroke> src = five();
    // (a) drawn: the last stroke a new object at every point, as a drag makes it
    MaskPlanes a(ctx);
    std::vector<StrokeRef> done;
    for (const Stroke& s : src) {
        std::vector<StrokeRef> list = done;
        list.emplace_back(s);
        for (size_t n = 1; n <= s.pts.size(); ++n) {
            Stroke t = s;
            t.pts.resize(n);
            list.back() = StrokeRef(t);
            a.plane(brush(1, list), W, H);
        }
        done = list;
    }
    uint64_t total = 0;
    for (const Stroke& s : src) total += stroke_dabs(s, aspect).size();
    const Counters ca = a.counters();
    std::printf("rebake_same: (a) rebakes %llu dabs %llu of %llu\n", (unsigned long long)ca.rebakes,
                (unsigned long long)ca.dabs_stamped, (unsigned long long)total);
    CHECK(ca.rebakes == 0);
    CHECK(ca.dabs_stamped == total);
    const MaskPart whole = brush(1, done);
    const std::vector<float> pa = read_plane(ctx, a.plane(whole, W, H));   // the same list: nothing stamped
    CHECK(a.counters().dabs_stamped == total && a.counters().rebakes == 0);
    // (b) in one go, (c) seven dabs a batch
    MaskPlanes b(ctx), c(ctx, 768 << 20, 7);
    const std::vector<float> pb = read_plane(ctx, b.plane(whole, W, H)), pc = read_plane(ctx, c.plane(whole, W, H));
    const bool ab = same_bits(pa, pb), bc = same_bits(pb, pc);
    std::printf("rebake_same: a=b %d b=c %d\n", int(ab), int(bc));
    CHECK(ab);
    CHECK(bc);
    CHECK(b.counters().rebakes == 0 && c.counters().rebakes == 0);
}

void prefix_rule(gpu::Context& ctx) {
    const int W = 600, H = 400;
    const std::vector<Stroke> src = five();
    const StrokeRef s0(src[0]);
    Stroke half = src[1];
    half.pts.resize(10);
    MaskPlanes mp(ctx);
    mp.plane(brush(1, {s0, StrokeRef(half)}), W, H);
    CHECK(mp.counters().rebakes == 0);
    // a longer last stroke with the same brush: incremental
    Stroke longer = src[1];
    longer.pts.resize(20);
    mp.plane(brush(1, {s0, StrokeRef(longer)}), W, H);
    CHECK(mp.counters().rebakes == 0);
    // the points continue but r differs: rebake
    Stroke r2 = src[1];
    r2.r *= 1.5;
    mp.plane(brush(1, {s0, StrokeRef(r2)}), W, H);
    const uint64_t after_r = mp.counters().rebakes;
    // the points continue but erase differs: rebake
    Stroke e2 = r2;
    e2.erase = !e2.erase;
    const StrokeRef e2ref(e2);
    mp.plane(brush(1, {s0, e2ref}), W, H);
    const uint64_t after_erase = mp.counters().rebakes;
    // the first stroke an equal copy (another pointer): rebake
    const StrokeRef s0copy(src[0]);
    mp.plane(brush(1, {s0copy, e2ref}), W, H);
    const uint64_t after_ptr = mp.counters().rebakes;
    std::printf("prefix_rule: rebakes after r %llu, erase %llu, pointer %llu\n", (unsigned long long)after_r,
                (unsigned long long)after_erase, (unsigned long long)after_ptr);
    CHECK(after_r == 1);
    CHECK(after_erase == 2);
    CHECK(after_ptr == 3);
    // the same brush as a new object, its first point moved, then with fewer points: each a rebake equal to a fresh bake
    Stroke moved = e2;
    moved.pts[0] = pack_point({unpack_point(moved.pts[0])[0] + 0.01, unpack_point(moved.pts[0])[1]});
    Stroke fewer = moved;
    fewer.pts.resize(fewer.pts.size() / 2);
    uint64_t want = 3;
    for (const Stroke& s : {moved, fewer}) {
        const MaskPart part = brush(1, {s0copy, StrokeRef(s)});
        const std::vector<float> got = read_plane(ctx, mp.plane(part, W, H));
        MaskPlanes fresh(ctx);
        const bool same = same_bits(got, read_plane(ctx, fresh.plane(part, W, H)));
        ++want;
        std::printf("prefix_rule: %s rebakes %llu, same as fresh %d\n", want == 4 ? "first point moved" : "fewer points",
                    (unsigned long long)mp.counters().rebakes, int(same));
        CHECK(mp.counters().rebakes == want);
        CHECK(same);
    }
}

// plan 29 task 5: every point of a stroke a new object (a drag), the last stroke's dabs stamped as they come
void draw(MaskPlanes& mp, int id, std::vector<StrokeRef>& done, const Stroke& s, int W, int H) {
    done.emplace_back(s);
    for (size_t n = 1; n <= s.pts.size(); ++n) {
        Stroke t = s;
        t.pts.resize(n);
        done.back() = StrokeRef(t);
        mp.plane(brush(id, done), W, H);
    }
}

// cpu_gpu_match (plan 29, Review Focus 5): feathers 0, 25, 50, 81, 100 at several flows and densities and two erasers, drawn point by
// point on the GPU, against stamp_cpu: within 1e-5 off the hard-step edge texels (mask.hpp's rule)
void cpu_gpu_match(gpu::Context& ctx) {
    const int W = 640, H = 427;
    const std::vector<Stroke> src = {stroke(wave({0.1, 0.3}, {0.9, 0.35}, 30, 0.05, 1.0), 0.07, 0, 100, 100),
                                     stroke(wave({0.1, 0.5}, {0.9, 0.55}, 30, 0.05, 1.5), 0.07, 25, 60, 100),
                                     stroke(wave({0.2, 0.8}, {0.8, 0.2}, 30, 0.04, 2.0), 0.09, 50, 100, 70),
                                     stroke(wave({0.1, 0.7}, {0.9, 0.65}, 30, 0.03, 1.0), 0.06, 81, 35, 100),
                                     stroke(wave({0.5, 0.1}, {0.55, 0.9}, 30, 0.06, 1.0), 0.08, 100, 100, 100),
                                     stroke(wave({0.15, 0.45}, {0.85, 0.5}, 30, 0.03, 1.5), 0.05, 50, 100, 100, true),
                                     stroke(wave({0.3, 0.2}, {0.6, 0.8}, 20, 0.02, 0.5), 0.1, 81, 70, 60, true)};
    MaskPlanes mp(ctx);
    std::vector<StrokeRef> done;
    for (const Stroke& s : src) draw(mp, 1, done, s, W, H);
    const Diff d = vs_cpu(read_plane(ctx, mp.plane(brush(1, done), W, H)), W, H, done);
    std::printf("cpu_gpu_match: %dx%d max |d| %.3g off %zu edge texels (mean v %.4f), rebakes %llu\n", W, H, d.worst, d.edge,
                d.sum / (double(W) * H), (unsigned long long)mp.counters().rebakes);
    CHECK(d.worst <= 1e-5);
    CHECK(double(d.edge) <= 2e-4 * W * H);   // a hard stroke of 30 points: 29 texels on 640 x 427
    CHECK(d.sum > 0);
    CHECK(mp.counters().rebakes == 0);
}

// stroke_prefix (plan 29): the prefix rule holds with a stroke's c in the scratch. A stroke drawn into part 1 goes on dab by dab
// (no rebake) while nothing else is stamped; a stroke stamped into part 2 between two of its points takes the scratch, so part 1's
// next point bakes it again (one rebake). Both planes equal a bake in one go, bit for bit.
void stroke_prefix(gpu::Context& ctx) {
    const int W = 900, H = 600;
    const std::vector<Stroke> src = five();
    MaskPlanes mp(ctx);
    std::vector<StrokeRef> one, two;
    draw(mp, 1, one, src[0], W, H);
    const uint64_t quiet = mp.counters().rebakes;
    // src[1] into part 1, with src[2] stamped into part 2 when it is half drawn
    one.emplace_back(src[1]);
    for (size_t n = 1; n <= src[1].pts.size(); ++n) {
        Stroke t = src[1];
        t.pts.resize(n);
        one.back() = StrokeRef(t);
        mp.plane(brush(1, one), W, H);
        if (n == src[1].pts.size() / 2) {
            two.emplace_back(src[2]);
            mp.plane(brush(2, two), W, H);
        }
    }
    const uint64_t after = mp.counters().rebakes;
    const std::vector<float> p1 = read_plane(ctx, mp.plane(brush(1, one), W, H)), p2 = read_plane(ctx, mp.plane(brush(2, two), W, H));
    MaskPlanes fresh(ctx);
    const bool same1 = same_bits(p1, read_plane(ctx, fresh.plane(brush(1, one), W, H)));
    const bool same2 = same_bits(p2, read_plane(ctx, fresh.plane(brush(2, two), W, H)));
    std::printf("stroke_prefix: rebakes drawing alone %llu, after part 2 took the scratch %llu; part 1 = one go %d, part 2 %d\n",
                (unsigned long long)quiet, (unsigned long long)after, int(same1), int(same2));
    CHECK(quiet == 0);
    CHECK(after == 1);
    CHECK(same1 && same2);
    // fix round 1: part 1's stroke (the last stamped: its rebake above restamped it) goes on twice with no rebake; end_strokes() frees the
    // scratch, and the stroke going on after it rebakes once and still equals one bake
    Stroke t = src[1];
    const auto grow = [&] {
        const Vec2 end = unpack_point(t.pts.back());
        t.pts.push_back(pack_point({end[0] + 0.01, end[1] + 0.005}));
        one.back() = StrokeRef(t);
        const uint64_t r = mp.counters().rebakes;
        mp.plane(brush(1, one), W, H);
        return mp.counters().rebakes - r;
    };
    const uint64_t r1 = grow(), r2 = grow();
    const uint64_t bytes = ctx.counters().device_bytes, scratch = mp.counters().scratch_bytes;
    mp.end_strokes();
    const bool freed = scratch > 0 && mp.counters().scratch_bytes == 0 && ctx.counters().device_bytes == bytes - scratch;
    const uint64_t r3 = grow();
    MaskPlanes again(ctx);
    const bool same3 = same_bits(read_plane(ctx, mp.plane(brush(1, one), W, H)), read_plane(ctx, again.plane(brush(1, one), W, H)));
    std::printf("stroke_prefix: going on %llu then %llu rebakes; end_strokes freed %llu bytes (%d), going on after it %llu rebake, = one go %d\n",
                (unsigned long long)r1, (unsigned long long)r2, (unsigned long long)scratch, int(freed), (unsigned long long)r3, int(same3));
    CHECK(r1 == 0 && r2 == 0);
    CHECK(freed);
    CHECK(r3 == 1);
    CHECK(same3);
}

// erase_edge_speed (plan 29 decision 8): the default eraser (r 0.05, feather 50, flow 100) rubbing the lower edge (y 0.62) of a painted
// part (14 zigzag strokes, r 0.08, as gui_drag_mask_erase's first had; it has 40 since fix round 1) on a 6000 x 4000 photo's plane (4096 x 2731), each move a point 0.008 of the
// width on (25 moves a leg, x 0.4 <-> 0.6, as the drag test): the planes' work of each move (dabs, rebakes) and its time from the call to
// the stamp done on the GPU; then the default brush the same way. Prints the numbers; no rebake, a few dabs a move, the plane = one go.
void erase_edge_speed(gpu::Context& ctx) {
    const int W = 6000, H = 4000;
    std::vector<StrokeRef> painted;
    for (int k = 0; k < 14; ++k) {
        std::vector<Vec2> pts;
        const double y0 = 0.15 + 0.35 * k / 13;
        for (int i = 0; i < 300; ++i) {
            const double t = i / 299.0;
            pts.push_back({0.1 + 0.8 * (k % 2 ? 1 - t : t), y0 + 0.02 * std::sin(t * 6 * std::numbers::pi)});
        }
        painted.emplace_back(stroke(pts, 0.08, 50, 100, 100));
    }
    std::vector<Vec2> rub;
    double x = 0.4;
    rub.push_back({x, 0.62});
    for (int i = 0; i < 125; ++i) rub.push_back({x += (i / 25) % 2 ? -0.008 : 0.008, 0.62});
    for (const bool erase : {true, false}) {
        MaskPlanes mp(ctx);
        mp.plane(brush(1, painted), W, H);
        ctx.flush();
        const Counters c0 = mp.counters();
        std::vector<StrokeRef> list = painted;
        list.emplace_back(stroke({rub[0]}, 0.05, 50, 100, 100, erase));
        std::vector<double> ms;
        for (size_t n = 1; n <= rub.size(); ++n) {
            const Stroke s = stroke({rub.begin(), rub.begin() + std::ptrdiff_t(n)}, 0.05, 50, 100, 100, erase);
            list.back() = StrokeRef(s);
            const auto t0 = std::chrono::steady_clock::now();
            mp.plane(brush(1, list), W, H);
            ctx.flush();
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        const Counters c1 = mp.counters();
        std::vector<double> sorted = ms;
        std::sort(sorted.begin(), sorted.end());
        const double per = double(c1.dabs_stamped - c0.dabs_stamped) / double(rub.size());
        const std::vector<float> got = read_plane(ctx, mp.plane(brush(1, list), W, H));
        MaskPlanes fresh(ctx);
        const bool same = same_bits(got, read_plane(ctx, fresh.plane(brush(1, list), W, H)));
        std::printf("erase_edge_speed [%s]: %zu moves, a move %.3f ms median (p90 %.3f, max %.3f), dabs %.2f a move, rebakes %llu, "
                    "scratch %zu B, = one go %d\n",
                    erase ? "eraser" : "brush", rub.size(), sorted[sorted.size() / 2], sorted[sorted.size() * 9 / 10], sorted.back(), per,
                    (unsigned long long)(c1.rebakes - c0.rebakes), c1.scratch_bytes, int(same));
        CHECK(c1.rebakes == c0.rebakes);
        CHECK(per <= 3);
        CHECK(same);
    }
}

void undo_rebake(gpu::Context& ctx) {
    const int W = 6000, H = 4000;   // plane 4096 x 2731
    const std::vector<StrokeRef> all = walk_strokes(200, 200, 0.05);
    const std::vector<StrokeRef> undone(all.begin(), all.end() - 1);
    MaskPlanes mp(ctx);
    mp.plane(brush(1, all), W, H);
    ctx.flush();
    const auto t0 = std::chrono::steady_clock::now();
    const gpu::Buffer& b = mp.plane(brush(1, undone), W, H);
    ctx.flush();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const std::vector<float> pu = read_plane(ctx, b);
    MaskPlanes fresh(ctx);
    const std::vector<float> pf = read_plane(ctx, fresh.plane(brush(1, undone), W, H));
    const bool same = same_bits(pu, pf);
    std::printf("undo_rebake: rebake of 199 strokes (200 points, r 0.05, 4096 x 2731) %.2f ms; rebakes %llu; same %d\n", ms,
                (unsigned long long)mp.counters().rebakes, int(same));
    CHECK(mp.counters().rebakes == 1);
    CHECK(same);
}

void lru_cap(gpu::Context& ctx) {
    const int W = 6000, H = 4000;
    const size_t one = size_t(4096) * 2731 * sizeof(float);
    MaskPlanes mp(ctx);
    std::vector<MaskPart> parts;
    for (int k = 0; k < 20; ++k)
        parts.push_back(brush(100 + k, {StrokeRef(stroke(wave({0.1, 0.05 + 0.045 * k}, {0.9, 0.05 + 0.045 * k}, 12, 0.02, 1.0),
                                                         0.02, 50, 100, 100))}));
    std::vector<float> first, fourth;
    bool none_freed = true;
    for (int k = 0; k < 20; ++k) {
        const gpu::Buffer& b = mp.plane(parts[size_t(k)], W, H);
        if (k == 0) first = read_plane(ctx, b);
        if (k == 3) fourth = read_plane(ctx, b);
        none_freed = none_freed && mp.counters().plane_bytes == size_t(k + 1) * one;
    }
    std::printf("lru_cap: 20 planes %zu bytes (none freed %d)\n", mp.counters().plane_bytes, int(none_freed));
    CHECK(none_freed);
    mp.plane(parts[0], W, H);   // used again (nothing to stamp): now the most recent, so parts 1, 2, 3 are the oldest
    CHECK(mp.counters().plane_bytes == 20 * one);
    std::vector<Mask> live(2);
    live[0].id = 1, live[1].id = 2;
    for (int k = 0; k < 20; ++k) live[size_t(k / 10)].parts.push_back(parts[size_t(k)]);
    mp.trim(live);
    const size_t kept = mp.counters().plane_bytes;
    std::printf("lru_cap: after trim %zu bytes = %zu planes (limit %zu)\n", kept, kept / one, size_t(768) << 20);
    CHECK(kept <= size_t(768) << 20);
    CHECK(kept == 17 * one);   // 768 MiB / 42.67 MiB = 17.998: the plan's "18" [estimate] is 17
    const std::vector<float> kept0 = read_plane(ctx, mp.plane(parts[0], W, H));   // kept: no plane added
    const bool p0_kept = mp.counters().plane_bytes == 17 * one;
    CHECK(p0_kept);
    CHECK(same_bits(first, kept0));
    const std::vector<float> again = read_plane(ctx, mp.plane(parts[3], W, H));   // freed: baked again
    const bool p3_freed = mp.counters().plane_bytes == 18 * one;
    std::printf("lru_cap: part 0 kept %d, part 3 freed %d\n", int(p0_kept), int(p3_freed));
    CHECK(p3_freed);
    CHECK(same_bits(fourth, again));
    CHECK(mp.counters().rebakes == 0);
}

void size_rule(gpu::Context& ctx) {
    using A = std::array<int, 2>;
    CHECK(MaskPlanes::plane_size(6000, 4000) == A{4096, 2731});
    CHECK(MaskPlanes::plane_size(4000, 6000) == A{2731, 4096});
    CHECK(MaskPlanes::plane_size(4096, 4096) == A{4096, 4096});
    CHECK(MaskPlanes::plane_size(300, 200) == A{300, 200});
    CHECK(MaskPlanes::plane_size(200, 300) == A{200, 300});
    CHECK(MaskPlanes::plane_size(9000, 3) == A{4096, 1});
    MaskPlanes mp(ctx);
    const MaskPart p = brush(1, {StrokeRef(stroke({{0.5, 0.5}}, 0.05, 50, 100, 100))});
    CHECK(mp.plane(p, 6000, 4000).size() == size_t(4096) * 2731 * 4);
    CHECK(mp.plane(p, 4000, 6000).size() == size_t(2731) * 4096 * 4);   // another key: (id, size)
    CHECK(mp.counters().plane_bytes == size_t(4096) * 2731 * 4 * 2);
    MaskPart lin;
    lin.kind = PartKind::linear;
    bool threw = false;
    try {
        mp.plane(lin, 600, 400);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    // an upright size not above 0
    for (const A& u : {A{0, 400}, A{600, 0}, A{-6, 4}}) {
        bool bad = false;
        try {
            mp.plane(p, u[0], u[1]);
        } catch (const std::invalid_argument&) {
            bad = true;
        }
        CHECK(bad);
    }
    // the circle is round on 2:3 too: the dab's texel radius in x equals its radius in y
    const std::vector<float> v = read_plane(ctx, mp.plane(p, 4000, 6000));
    const int w = 2731, h = 4096;
    int rx = 0, ry = 0;
    for (int i = w / 2; i < w && v[size_t(h / 2) * w + size_t(i)] > 0; ++i) ++rx;
    for (int j = h / 2; j < h && v[size_t(j) * w + size_t(w / 2)] > 0; ++j) ++ry;
    std::printf("size_rule: 2:3 dab radius %d x %d texels\n", rx, ry);
    CHECK(std::abs(rx - ry) <= 1);
    CHECK(std::abs(rx - int(0.05 * 4096)) <= 2);
}

void freed(gpu::Context& ctx) {
    MaskPlanes mp(ctx);
    const MaskPart p = brush(7, {StrokeRef(stroke({{0.3, 0.3}, {0.6, 0.5}}, 0.05, 50, 100, 100))});
    const MaskPart q = brush(8, {StrokeRef(stroke({{0.7, 0.3}, {0.2, 0.8}}, 0.05, 50, 100, 100))});
    mp.plane(p, 6000, 4000);
    mp.plane(q, 3000, 2000);
    ctx.flush();
    const uint64_t before = ctx.counters().device_bytes;
    const size_t pb = mp.counters().plane_bytes, sb = mp.counters().scratch_bytes;
    mp.trim({});
    const uint64_t after = ctx.counters().device_bytes;
    std::printf("freed: device %llu -> %llu, planes %zu, scratch %zu\n", (unsigned long long)before, (unsigned long long)after, pb, sb);
    CHECK(pb > 0);
    CHECK(sb == size_t(4096) * 2731 * 8);   // plan 29: 8 bytes a texel of the larger plane
    CHECK(before - after == pb + sb);
    CHECK(mp.counters().plane_bytes == 0 && mp.counters().scratch_bytes == 0);
}

// plan 24 task 6 review F1: two photos, landscape then portrait, with the same part id. trim(live) keeps the old photo's plane (its id is
// live at any size), so the render thread frees every plane with trim({}) when a Load changes the photo.
void photo_change(gpu::Context& ctx) {
    MaskPlanes mp(ctx);
    Mask m;
    m.id = 1;
    m.parts = {brush(1, {StrokeRef(stroke({{0.5, 0.5}}, 0.05, 50, 100, 100))})};
    mp.plane(m.parts[0], 6000, 4000);
    mp.plane(m.parts[0], 4000, 6000);
    const size_t one = size_t(4096) * 2731 * 4;
    mp.trim({m});
    const size_t kept = mp.counters().plane_bytes;
    mp.trim({});
    std::printf("photo_change: trim(live) keeps %zu B, trim({}) leaves %zu B\n", kept, mp.counters().plane_bytes);
    CHECK(kept == one * 2);
    CHECK(mp.counters().plane_bytes == 0);
}

// ---- apply (plan 24 task 5)

std::vector<float> read_floats(gpu::Context& ctx, const gpu::Buffer& b, size_t n) {
    gpu::Buffer host(ctx, n * sizeof(float), gpu::Memory::Host);
    gpu::copy_buffer(ctx, const_cast<gpu::Buffer&>(b), host, n * sizeof(float));
    std::vector<float> v(n);
    std::memcpy(v.data(), host.data(), n * sizeof(float));
    return v;
}

MaskPart radial(int id, Vec2 c, double rx, double ry, double angle, double feather, Join j = Join::add, bool invert = false) {
    MaskPart p;
    p.id = id, p.kind = PartKind::radial, p.join = j, p.invert = invert;
    p.centre = c, p.rx = rx, p.ry = ry, p.angle = angle, p.feather = feather;
    return p;
}

MaskPart linear(int id, Vec2 a, Vec2 b, Join j = Join::add, bool invert = false) {
    MaskPart p;
    p.id = id, p.kind = PartKind::linear, p.join = j, p.invert = invert;
    p.a = a, p.b = b;
    return p;
}

Mask mask(int id, std::vector<MaskPart> parts, const EditLayer& e, double amount = 100) {
    Mask m;
    m.id = id, m.amount = amount, m.edit = e, m.parts = std::move(parts);
    return m;
}

std::vector<float> render_out(Pipeline& p, const RenderSettings& s) {
    p.configure(s);
    p.render_gpu();
    std::vector<float> out(size_t(p.width()) * size_t(p.height()) * 3);
    p.read_output(out);
    return out;
}

// the last render's mask_view, n floats
std::vector<float> view_m(gpu::Context& ctx, const Pipeline& p, size_t n) {
    const gpu::Buffer* b = p.mask_view();
    CHECK(b != nullptr);
    return b ? read_floats(ctx, *b, n) : std::vector<float>(n, -1.f);
}

struct Prof {
    bool any = false, part = false, blend = false, edit = false, expose = false, develop = false;
    double mask_ms = 0;   // GPU ms of the encode/mask_* commands
};
Prof profile(gpu::Context& ctx) {
    Prof p;
    for (const gpu::ProfileRecord& r : ctx.take_profile()) {
        const std::string& l = r.label;
        p.any = p.any || l.find("mask") != std::string::npos;
        p.part = p.part || l.find("mask_part/") != std::string::npos;
        p.blend = p.blend || l.find("mask_blend/") != std::string::npos;
        p.edit = p.edit || l.find("mask_edit/") != std::string::npos;
        p.expose = p.expose || l.starts_with("expose/");
        p.develop = p.develop || l.starts_with("develop/");
        if (l.find("encode/mask_") != std::string::npos && r.gpu_ms > 0) p.mask_ms += r.gpu_ms;
    }
    return p;
}

// the CPU planes of a mask's brush parts (stamp_cpu, MaskPlanes' size and aspect)
struct CpuPlanes {
    std::vector<Plane> store;
    PlaneSet set;
    CpuPlanes(const Mask& m, int uw, int uh) {
        const std::array<int, 2> sz = MaskPlanes::plane_size(uw, uh);
        store.reserve(m.parts.size());
        for (const MaskPart& p : m.parts) {
            if (p.kind != PartKind::brush) continue;
            store.push_back({sz[0], sz[1], std::vector<float>(size_t(sz[0]) * size_t(sz[1]), 0.f)});
            for (const StrokeRef& s : p.strokes) stamp_cpu(store.back(), stroke_dabs(*s, double(sz[0]) / sz[1]));
            set[p.id] = &store.back();
        }
    }
};

// the largest |GPU m - mask_value_cpu| over an ow x oh output with frame f (S of uw x uh)
double worst_vs_cpu(const std::vector<float>& m, int ow, int oh, const Mat3& f, const Mask& mk, int uw, int uh) {
    const CpuPlanes cp(mk, uw, uh);
    double worst = 0;
    for (int v = 0; v < oh; ++v)
        for (int u = 0; u < ow; ++u) {
            const Vec2 s = mask_frame_point(f, {(u + 0.5) / ow, (v + 0.5) / oh});
            const float c = mask_value_cpu(mk, cp.set, s, double(uw) / uh);
            worst = std::max(worst, double(std::abs(m[size_t(v) * size_t(ow) + size_t(u)] - c)));
        }
    return worst;
}

bool bits_at(const std::vector<float>& a, const std::vector<float>& b, size_t px) {
    return std::memcmp(&a[px * 3], &b[px * 3], 3 * sizeof(float)) == 0;
}

EditLayer edit_ab() {   // a visible pointwise edit
    EditLayer e;
    e.contrast = 30, e.saturation = 40, e.shadows = 20;
    return e;
}

std::vector<StrokeRef> soft_strokes() {   // feather 50: no hard-step edge texels (mask.hpp's rule)
    return {StrokeRef(stroke(wave({0.15, 0.3}, {0.85, 0.45}, 30, 0.06, 1.0), 0.07, 50, 90, 100)),
            StrokeRef(stroke(wave({0.3, 0.75}, {0.7, 0.25}, 20, 0.04, 2.0), 0.05, 60, 70, 80))};
}

// no_mask_bits: no masks (empty list, set_masks(nullptr)) = today's bits, no mask_* command, the same device bytes; a mask render on
// the film path is a K2 hit; emptying the list again gives the first bits and frees the mask buffers.
void no_mask_bits(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    const Mat3 frame = mask_frame(RenderSettings{}, W, H, false);
    for (const char* film : {"kodak_portra_400", ""}) {
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        RenderSettings s;
        s.film = film;
        p.set_input(in, W, H);
        ctx.take_profile();
        const std::vector<float> a = render_out(p, s);
        const Prof pa = profile(ctx);
        const uint64_t ba = ctx.counters().device_bytes;
        p.set_masks(&mp, frame, W, H);   // planes, but no masks
        const std::vector<float> b = render_out(p, s);
        const Prof pb = profile(ctx);
        const uint64_t bb = ctx.counters().device_bytes;
        RenderSettings sm = s;
        sm.masks = {mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.2, 0, 0.5), brush(2, soft_strokes())}, edit_ab())};
        p.set_masks(nullptr, frame, W, H);   // masks, but no planes
        const std::vector<float> c = render_out(p, sm);
        const Prof pc = profile(ctx);
        const uint64_t bc = ctx.counters().device_bytes;
        p.set_masks(&mp, frame, W, H);
        const std::vector<float> d = render_out(p, sm);
        const Prof pd = profile(ctx);
        EditLayer ec;
        ec.clarity = 50;   // a Texture / Clarity mask: on film None dir_tmp_ is grown for it, then freed at "e"
        RenderSettings sc = s;
        sc.masks = {mask(3, {radial(3, {0.5, 0.5}, 0.3, 0.2, 0, 0.5)}, ec)};
        const std::vector<float> dc = render_out(p, sc);
        const uint64_t bdc = ctx.counters().device_bytes;
        p.set_masks(&mp, frame, W, H);
        const std::vector<float> e = render_out(p, s);   // the list emptied again
        const uint64_t be = ctx.counters().device_bytes;
        std::printf("no_mask_bits [%s]: Clarity mask render differs %d, bytes %llu\n", *film ? film : "film None", int(!same_bits(a, dc)),
                    (unsigned long long)bdc);
        CHECK(!same_bits(a, dc));
        std::printf("no_mask_bits [%s]: a=b %d a=c %d a=e %d, mask commands %d %d %d, bytes %llu %llu %llu, e - planes %llu, "
                    "mask render: expose %d develop %d part %d blend %d, differs %d\n",
                    *film ? film : "film None", int(same_bits(a, b)), int(same_bits(a, c)), int(same_bits(a, e)), int(pa.any),
                    int(pb.any), int(pc.any), (unsigned long long)ba, (unsigned long long)bb, (unsigned long long)bc,
                    (unsigned long long)(be - mp.counters().plane_bytes - mp.counters().scratch_bytes), int(pd.expose), int(pd.develop), int(pd.part), int(pd.blend),
                    int(!same_bits(a, d)));
        CHECK(same_bits(a, b) && same_bits(a, c) && same_bits(a, e));
        CHECK(!pa.any && !pb.any && !pc.any);
        CHECK(ba == bb && ba == bc);
        CHECK(be - mp.counters().plane_bytes - mp.counters().scratch_bytes == ba);   // m, the view and the mask tables freed; the planes (and plan 29's scratch) are MaskPlanes'
        CHECK(pd.part && pd.blend && !same_bits(a, d));
        if (*film) CHECK(!pd.expose && !pd.develop);   // a mask-only change: K2
    }
}

// k0_k1: where m = 0 the output is the no-mask render's bits; where m = 1 (amount 100) the render with the mask's edit as the global
// edit. Film and a pointwise edit; film None (from a fresh pipeline: no dir_tmp_ yet) and Clarity + Texture (B7's grow).
void k0_k1(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    const Mat3 frame = mask_frame(RenderSettings{}, W, H, false);
    for (const bool film : {true, false}) {
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        RenderSettings s;
        if (!film) s.film = "";
        EditLayer e = film ? edit_ab() : EditLayer{};
        if (!film) e.clarity = 60, e.texture = 30;
        p.set_input(in, W, H);
        p.set_masks(&mp, frame, W, H);
        p.set_mask_view(5);
        const std::vector<float> base = render_out(p, s);
        RenderSettings sg = s;
        sg.edit = e;
        const std::vector<float> glob = render_out(p, sg);
        const uint64_t before = ctx.counters().device_bytes;
        RenderSettings sm = s;
        // hard edges: m is exactly 0 or 1
        sm.masks = {mask(5, {radial(1, {0.45, 0.5}, 0.22, 0.15, 10, 0)}, e)};
        const std::vector<float> got = render_out(p, sm);
        const uint64_t grew = ctx.counters().device_bytes - before;
        const std::vector<float> m = view_m(ctx, p, size_t(W) * H);
        size_t n0 = 0, n1 = 0, other = 0, bad0 = 0, bad1 = 0;
        for (size_t i = 0; i < m.size(); ++i) {
            if (m[i] == 0.f) {
                ++n0;
                bad0 += !bits_at(got, base, i);
            } else if (m[i] == 1.f) {
                ++n1;
                bad1 += !bits_at(got, glob, i);
            } else {
                ++other;
            }
        }
        std::printf("k0_k1 [%s]: m=0 %zu px (%zu differ from no mask), m=1 %zu px (%zu differ from the global edit), other %zu; "
                    "device +%llu B\n",
                    film ? "film, pointwise" : "film None, Clarity + Texture", n0, bad0, n1, bad1, other, (unsigned long long)grew);
        CHECK(n0 > 0 && n1 > 0 && other == 0 && bad0 == 0 && bad1 == 0);
        CHECK(!same_bits(base, glob));
        // film None: dir_tmp_ (W x H x 12) and the view (W x H x 4) are new
        if (!film) CHECK(grew >= uint64_t(W) * H * 16);
    }
}

// vs_cpu: linear + radial + brush (subtract) + an inverted intersect, through a crop and an angle, against mask_value_cpu.
// The brush is soft (feather 50 and 60): no hard-step edge texels (ruling 3).
void vs_cpu_m(gpu::Context& ctx, const Baked& baked) {
    const int uw = 900, uh = 600;
    RenderSettings s;
    s.film = "";
    s.geometry.cx = 0.48, s.geometry.cy = 0.52, s.geometry.w = 0.8, s.geometry.h = 0.75, s.geometry.angle = 4;
    const PxSize o = geometry_size(uw, uh, s.geometry);
    const Mat3 f = mask_frame(s, uw, uh, false);
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_input(scene(o.w, o.h), o.w, o.h);
    p.set_masks(&mp, f, uw, uh);
    p.set_mask_view(7);
    const Mask mk = mask(7, {linear(1, {0.2, 0.3}, {0.7, 0.6}), radial(2, {0.6, 0.45}, 0.2, 0.12, 25, 0.7),
                             brush(3, soft_strokes(), Join::subtract), linear(4, {0.9, 0.1}, {0.5, 0.5}, Join::intersect, true)},
                         edit_ab(), 70);
    s.masks = {mk};
    render_out(p, s);
    const std::vector<float> m = view_m(ctx, p, size_t(o.w) * o.h);
    const double worst = worst_vs_cpu(m, o.w, o.h, f, mk, uw, uh);
    double sum = 0;
    for (const float v : m) sum += v;
    Mask added = mk;   // the subtract carves: the same parts with the brush added are far from m
    added.parts[2].join = Join::add;
    const double carve = worst_vs_cpu(m, o.w, o.h, f, added, uw, uh);
    std::printf("vs_cpu: %dx%d of S %dx%d, max |m - mask_value_cpu| %.3g (mean m %.3f); brush added instead: %.3g\n", o.w, o.h, uw,
                uh, worst, sum / double(m.size()), carve);
    CHECK(worst <= 1e-4);
    CHECK(sum > 0 && carve > 0.1);
}

// order: two masks in either order differ, and each equals the CPU's blend in that order (apply_edit_pointwise, then lerp by k)
void order(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
    EditLayer ea, eb;
    ea.brightness = 40;
    eb.contrast = 40, eb.saturation = -30;
    const Mask A = mask(1, {radial(1, {0.4, 0.5}, 0.3, 0.25, 0, 0.8)}, ea, 80);
    const Mask B = mask(2, {linear(2, {0.2, 0.2}, {0.8, 0.8})}, eb, 100);
    const std::vector<float> base = render_out(p, s);
    s.masks = {A, B};
    p.set_mask_view(1);
    const std::vector<float> ab = render_out(p, s);
    const std::vector<float> ma = view_m(ctx, p, size_t(W) * H);
    p.set_mask_view(2);
    render_out(p, s);
    const std::vector<float> mb = view_m(ctx, p, size_t(W) * H);
    s.masks = {B, A};
    const std::vector<float> ba = render_out(p, s);
    const double mid = edit_mid_grey(output_oetf(s.output_space));
    const auto cpu = [&](const std::vector<const Mask*>& seq) {
        std::vector<float> o = base;
        for (const Mask* mk : seq) {
            const std::vector<float>& m = mk == &A ? ma : mb;
            for (size_t i = 0; i < m.size(); ++i) {
                const float k = float(mk->amount / 100) * m[i];
                if (!(k > 0)) continue;
                const Vec3 t = apply_edit_pointwise({o[3 * i], o[3 * i + 1], o[3 * i + 2]}, mk->edit, mid);
                for (size_t c = 0; c < 3; ++c) o[3 * i + c] = k >= 1 ? float(t[c]) : o[3 * i + c] + (float(t[c]) - o[3 * i + c]) * k;
            }
        }
        return o;
    };
    const auto max_abs = [](const std::vector<float>& x, const std::vector<float>& y) {
        double w = 0;
        for (size_t i = 0; i < x.size(); ++i) w = std::max(w, double(std::abs(x[i] - y[i])));
        return w;
    };
    const double dab = max_abs(ab, cpu({&A, &B})), dba = max_abs(ba, cpu({&B, &A})), apart = max_abs(ab, ba);
    std::printf("order: A then B vs CPU %.3g, B then A vs CPU %.3g, the two orders apart %.3g\n", dab, dba, apart);
    CHECK(dab <= 1e-5 && dba <= 1e-5);
    CHECK(apart > 1e-3);
}

// placement (R5): the mask tail runs after the global edit layer and Tone Curve. With m = 1 everywhere (amount 100), the
// picture is the mask's edit applied to the global render (CPU, within 1e-5).
void placement(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    s.edit.brightness = 20, s.edit.contrast = 25;
    s.tone_curve[CurveChannel::Rgb].points = {{0, 0}, {0.3, 0.22}, {0.7, 0.8}, {1, 1}};
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
    const std::vector<float> base = render_out(p, s);
    EditLayer e;
    e.brightness = -30, e.saturation = 30;
    s.masks = {mask(1, {radial(1, {0.5, 0.5}, 2, 2, 0, 0)}, e)};   // m = 1 over the whole picture
    const std::vector<float> got = render_out(p, s);
    const double mid = edit_mid_grey(output_oetf(s.output_space));
    double worst = 0;
    for (size_t i = 0; i < size_t(W) * H; ++i) {
        const Vec3 t = apply_edit_pointwise({base[3 * i], base[3 * i + 1], base[3 * i + 2]}, e, mid);
        for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(double(got[3 * i + c]) - double(float(t[c]))));
    }
    std::printf("placement: mask edit after the global tail vs CPU %.3g\n", worst);
    CHECK(worst <= 1e-5);
}

// hidden_skipped: a hidden mask, one at amount 0 and one with identity adjustments record no mask pass and leave the bits; viewed,
// only their m is computed (mask_part, no blend); not viewed, their brush parts stamp no plane (R5, R6)
void hidden_skipped(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
    const std::vector<float> base = render_out(p, s);
    Mask hidden = mask(1, {radial(1, {0.4, 0.5}, 0.3, 0.25, 0, 0.5), brush(11, soft_strokes())}, edit_ab());
    hidden.show = false;
    const Mask zero = mask(2, {radial(2, {0.6, 0.5}, 0.3, 0.25, 0, 0.5), brush(12, soft_strokes())}, edit_ab(), 0);
    const Mask ident = mask(3, {radial(3, {0.5, 0.4}, 0.3, 0.25, 0, 0.5), brush(13, soft_strokes())}, EditLayer{});
    s.masks = {hidden, zero, ident};
    ctx.take_profile();
    const std::vector<float> none = render_out(p, s);
    const Prof pn = profile(ctx);
    const bool no_view = p.mask_view() == nullptr;
    const size_t planes0 = mp.counters().plane_bytes;   // skipped, not viewed: their brush parts stamp no plane
    std::printf("hidden_skipped: bits %d, any mask command %d, no view %d, plane bytes %zu\n", int(same_bits(base, none)), int(pn.any),
                int(no_view), planes0);
    CHECK(same_bits(base, none) && !pn.any && no_view && planes0 == 0);
    for (const int id : {1, 2, 3}) {
        p.set_mask_view(id);
        const std::vector<float> got = render_out(p, s);
        const Prof pv = profile(ctx);
        const std::vector<float> m = view_m(ctx, p, size_t(W) * H);
        double sum = 0;
        for (const float v : m) sum += v;
        std::printf("hidden_skipped: view %d: bits %d, part %d blend %d, mean m %.3f, plane bytes %zu\n", id, int(same_bits(base, got)),
                    int(pv.part), int(pv.blend), sum / double(m.size()), size_t(mp.counters().plane_bytes));
        CHECK(same_bits(base, got) && pv.part && !pv.blend && !pv.edit && sum > 0);
        CHECK(mp.counters().plane_bytes > 0);   // the viewed mask's brush plane
    }
}

// mask_follows_crop (Review Focus 1): a radial's m, weighted by each output pixel's area in S and taken back to S, has the same
// centroid and mass under a crop, an angle, a quarter turn, a mirror and a Transform as without them
void mask_follows_crop(gpu::Context& ctx, const Baked& baked) {
    const int uw = 600, uh = 400;
    const Vec2 centre{0.42, 0.55};
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    struct Case {
        const char* name;
        Geometry g;
        Transform t;
    };
    std::vector<Case> cases(7);
    cases[0].name = "none";
    cases[1].name = "crop";
    cases[1].g.w = 0.8, cases[1].g.h = 0.8, cases[1].g.cx = 0.52, cases[1].g.cy = 0.48;
    cases[2].name = "angle 6 + crop";
    cases[2].g = cases[1].g, cases[2].g.angle = 6;
    cases[3].name = "turn 1";
    cases[3].g.turn = 1;
    cases[4].name = "turn 3 + mirror + crop";
    cases[4].g = cases[1].g, cases[4].g.turn = 3, cases[4].g.mirror = true;
    cases[5].name = "transform vertical 25, rotate 3";
    cases[5].t.vertical = 25, cases[5].t.rotate = 3;
    cases[6].name = "angle -5, turn 2, mirror, crop, transform horizontal -20";
    cases[6].g = cases[1].g, cases[6].g.angle = -5, cases[6].g.turn = 2, cases[6].g.mirror = true;
    cases[6].t.horizontal = -20;
    double c0x = 0, c0y = 0, mass0 = 0;
    for (size_t k = 0; k < cases.size(); ++k) {
        RenderSettings s;
        s.film = "";
        s.geometry = cases[k].g;
        s.transform = cases[k].t;
        s.masks = {mask(1, {radial(1, centre, 0.14, 0.1, 20, 0.6)}, edit_ab())};
        const PxSize o = geometry_size(uw, uh, s.geometry);
        const Mat3 f = mask_frame(s, uw, uh, false);
        p.set_input(std::vector<float>(size_t(o.w) * o.h * 3, 0.18f), o.w, o.h);
        p.set_masks(&mp, f, uw, uh);
        p.set_mask_view(1);
        render_out(p, s);
        const std::vector<float> m = view_m(ctx, p, size_t(o.w) * o.h);
        double sx = 0, sy = 0, mass = 0;
        for (int v = 0; v < o.h; ++v)
            for (int u = 0; u < o.w; ++u) {
                const double w = m[size_t(v) * size_t(o.w) + size_t(u)];
                if (w == 0) continue;
                const auto S = [&](double du, double dv) { return mask_frame_point(f, {(u + 0.5 + du) / o.w, (v + 0.5 + dv) / o.h}); };
                const Vec2 c = S(0, 0), x0 = S(-0.5, 0), x1 = S(0.5, 0), y0 = S(0, -0.5), y1 = S(0, 0.5);
                const double ex0 = x1[0] - x0[0], ex1 = x1[1] - x0[1], ey0 = y1[0] - y0[0], ey1 = y1[1] - y0[1];
                const double area = std::abs(ex0 * ey1 - ex1 * ey0);   // the pixel's area in S
                sx += w * area * c[0], sy += w * area * c[1], mass += w * area;
            }
        const double cx = sx / mass, cy = sy / mass;
        if (k == 0) c0x = cx, c0y = cy, mass0 = mass;
        std::printf("mask_follows_crop %-55s %4dx%-4d centroid (%.5f, %.5f) d (%.2g, %.2g), mass / none %.4f\n", cases[k].name, o.w, o.h,
                    cx, cy, cx - c0x, cy - c0y, mass / mass0);
        CHECK(std::abs(cx - c0x) <= 1e-3 && std::abs(cy - c0y) <= 1e-3);
        CHECK(std::abs(mass / mass0 - 1) <= 0.02);
    }
    CHECK(std::abs(c0x - centre[0]) <= 1e-3 && std::abs(c0y - centre[1]) <= 1e-3);
}

// full_vs_preview (Review Focus 2): the same S frame and planes give the same m on the original (4096 x 2731) and its preview (1024);
// also the mask_* GPU ms of one mask at both sizes (Step 4)
void full_vs_preview(gpu::Context& ctx, const Baked& baked) {
    const int W = 4096, H = 2731;
    RenderSettings s;
    s.film = "";
    const Mat3 f = mask_frame(s, W, H, false);
    MaskPlanes mp(ctx);
    s.masks = {mask(1, {radial(1, {0.55, 0.45}, 0.25, 0.15, -15, 0.6), brush(2, soft_strokes()), linear(3, {0.1, 0.9}, {0.3, 0.6}, Join::subtract)},
                    edit_ab())};
    Pipeline full(ctx, baked), prev(ctx, baked);
    full.set_input(std::vector<float>(size_t(W) * H * 3, 0.18f), W, H);
    prev.set_input_downscaled(full, 1024);
    const int w = prev.width(), h = prev.height();
    for (Pipeline* q : {&full, &prev}) {
        q->set_masks(&mp, f, W, H);
        q->set_mask_view(1);
    }
    render_out(full, s);
    ctx.take_profile();
    render_out(full, s);   // the planes are stamped: the second render times the mask passes alone
    const double ms_full = profile(ctx).mask_ms;
    const std::vector<float> mf = view_m(ctx, full, size_t(W) * H);
    render_out(prev, s);
    ctx.take_profile();
    render_out(prev, s);
    const double ms_prev = profile(ctx).mask_ms;
    const std::vector<float> mpv = view_m(ctx, prev, size_t(w) * h);
    double sum = 0, msum = 0;
    for (int v = 0; v < h; ++v)
        for (int u = 0; u < w; ++u) {
            const int x0 = u * W / w, x1 = (u + 1) * W / w, y0 = v * H / h, y1 = (v + 1) * H / h;
            double a = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) a += mf[size_t(y) * W + size_t(x)];
            a /= double(x1 - x0) * (y1 - y0);
            sum += std::abs(a - mpv[size_t(v) * size_t(w) + size_t(u)]);
            msum += a;
        }
    const double mean = sum / (double(w) * h);
    std::printf("full_vs_preview: %dx%d boxed to %dx%d vs the preview: mean |d| %.4g (mean m %.3f)\n", W, H, w, h, mean,
                msum / (double(w) * h));
    std::printf("mask_time: one mask (radial + brush + linear, pointwise edit): %dx%d %.3f ms, %dx%d %.3f ms (GPU, encode/mask_*)\n", W, H,
                ms_full, w, h, ms_prev);
    CHECK(mean <= 0.01);
    CHECK(msum > 0);
}

// lens_toggle (Review Focus 5, R14): the lens changes neither the frame nor m; turned on again, the output is the first, bit for bit
void lens_toggle(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    s.masks = {mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.2, 0, 0.5), brush(2, soft_strokes())}, edit_ab())};
    p.set_input(scene(W, H), W, H);
    p.set_mask_view(1);
    std::vector<std::vector<float>> outs, ms;
    std::vector<Mat3> frames;
    for (const bool on : {true, false, true}) {
        s.lens.profile = on;
        frames.push_back(mask_frame(s, W, H, false));
        p.set_masks(&mp, frames.back(), W, H);
        outs.push_back(render_out(p, s));
        ms.push_back(view_m(ctx, p, size_t(W) * H));
    }
    const bool frame_same = std::memcmp(&frames[0], &frames[1], sizeof(Mat3)) == 0;
    std::printf("lens_toggle: frame same %d, m same %d %d, output on again = first %d\n", int(frame_same), int(same_bits(ms[0], ms[1])),
                int(same_bits(ms[0], ms[2])), int(same_bits(outs[0], outs[2])));
    CHECK(frame_same && same_bits(ms[0], ms[1]) && same_bits(ms[0], ms[2]) && same_bits(outs[0], outs[2]));
}

// reduced_grain: render_reduced_grain applies the masks at w2 x h2 (m against mask_value_cpu; m = 0 the no-mask bits)
void reduced_grain(gpu::Context& ctx, const Baked& baked) {
    const int W = 240, H = 160, w2 = 120, h2 = 80;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    const Mat3 f = mask_frame(s, W, H, false);
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, f, W, H);
    p.set_mask_view(4);
    std::vector<float> base(size_t(w2) * h2 * 3), got(base.size());
    p.configure(s);
    p.render_reduced_grain(w2, h2, base);
    const Mask mk = mask(4, {radial(1, {0.6, 0.6}, 0.15, 0.15, 0, 0.5), linear(2, {0.1, 0.1}, {0.3, 0.3})}, edit_ab(), 90);
    s.masks = {mk};
    p.configure(s);
    p.render_reduced_grain(w2, h2, got);
    const std::vector<float> m = view_m(ctx, p, size_t(w2) * h2);
    const double worst = worst_vs_cpu(m, w2, h2, f, mk, W, H);
    size_t zero = 0, bad = 0, moved = 0;
    for (size_t i = 0; i < m.size(); ++i) {
        if (m[i] == 0.f) {
            ++zero;
            bad += !bits_at(got, base, i);
        } else {
            moved += !bits_at(got, base, i);
        }
    }
    std::printf("reduced_grain: %dx%d, m vs CPU %.3g, m=0 %zu px (%zu differ), m>0 moved %zu px\n", w2, h2, worst, zero, bad, moved);
    CHECK(worst <= 1e-4 && zero > 0 && bad == 0 && moved > 0);
}

// curve_in_mask: a mask with only a Tone Curve is, at m = 1, the global Tone Curve's render bit for bit (and at m = 0 no mask's)
void curve_in_mask(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    RenderSettings s;
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
    p.set_mask_view(3);
    CurveSet curve;
    curve[CurveChannel::Rgb].points = {{0, 0}, {0.3, 0.2}, {0.7, 0.85}, {1, 1}};
    curve[CurveChannel::Red].points = {{0, 0.05}, {1, 0.95}};
    const std::vector<float> base = render_out(p, s);
    RenderSettings sg = s;
    sg.tone_curve = curve;
    const std::vector<float> glob = render_out(p, sg);
    Mask mk = mask(3, {radial(1, {0.5, 0.5}, 0.25, 0.2, 0, 0)}, EditLayer{});
    mk.tone_curve = curve;
    s.masks = {mk};
    const std::vector<float> got = render_out(p, s);
    const std::vector<float> m = view_m(ctx, p, size_t(W) * H);
    size_t n0 = 0, n1 = 0, bad = 0;
    for (size_t i = 0; i < m.size(); ++i) {
        if (m[i] == 0.f) ++n0, bad += !bits_at(got, base, i);
        else if (m[i] == 1.f) ++n1, bad += !bits_at(got, glob, i);
        else ++bad;
    }
    std::printf("curve_in_mask: m=0 %zu px, m=1 %zu px, mismatches %zu\n", n0, n1, bad);
    CHECK(n0 > 0 && n1 > 0 && bad == 0);
}

// planes_over_cap (mask speed T2): 20 brush parts in two masks with room for 4 planes. A render never holds more than the cap after
// a mask is folded (the planes just used are dropped and baked again next time) and its picture is that of planes with room for
// all, also after a stroke goes on.
void planes_over_cap(gpu::Context& ctx, const Baked& baked) {
    const int W = 300, H = 200;
    const size_t one = size_t(W) * H * sizeof(float);
    RenderSettings s;
    s.film = "";
    const auto parts = [](int first, int n) {   // part id's stroke, n points
        std::vector<MaskPart> v;
        for (int k = 0; k < 10; ++k)
            v.push_back(brush(first + k, {StrokeRef(stroke(wave({0.1, 0.08 + 0.09 * k}, {0.9, 0.08 + 0.09 * k}, n, 0.02, 1.0), 0.03, 50, 80, 100))}));
        return v;
    };
    EditLayer e;
    e.contrast = 40;
    s.masks = {mask(1, parts(1, 12), e), mask(2, parts(11, 12), e, 60)};
    const Mat3 f = mask_frame(s, W, H, false);
    Pipeline p(ctx, baked);
    p.set_input(scene(W, H), W, H);
    MaskPlanes big(ctx), small(ctx, 4 * one);
    const auto run = [&](MaskPlanes& mp) {
        p.set_masks(&mp, f, W, H);
        return render_out(p, s);
    };
    const std::vector<float> a = run(big), b = run(small);
    const size_t held = small.counters().plane_bytes;
    Stroke longer = *s.masks[1].parts[9].strokes[0];
    longer.pts.push_back(pack_point({0.95, 0.95}));
    s.masks[1].parts[9].strokes = {StrokeRef(longer)};
    const std::vector<float> a2 = run(big), b2 = run(small);
    std::printf("planes_over_cap: held %zu of %zu B (cap %zu), same %d, after a longer stroke %d\n", held, big.counters().plane_bytes,
                4 * one, int(same_bits(a, b)), int(same_bits(a2, b2)));
    CHECK(held <= 4 * one && small.counters().plane_bytes <= 4 * one);
    CHECK(same_bits(a, b) && same_bits(a2, b2));
    CHECK(!same_bits(a, a2));
    p.set_masks(nullptr, f, W, H);
}

// full_capped_same (R6, B5): the mask_full tree (8 masks x 16 parts, 64 brush parts) with the default 768 MiB MaskPlanes equals the
// render with an uncapped one, bit for bit, also after trim() freed planes between two renders (they are baked again)
void full_capped_same(gpu::Context& ctx, const Baked& baked) {
    const int uw = 2200, uh = 1467, W = 300, H = 200;   // 64 planes of 2200 x 1467 = 788 MiB: above the cap
    RenderSettings s;
    s.film = "";
    Lcg g{777};
    int pid = 1;
    for (int i = 0; i < kMaxMasks; ++i) {
        EditLayer e;
        e.contrast = -30 + 8 * i, e.saturation = 20 - 5 * i, e.highlights = 10 * (i % 3);
        std::vector<MaskPart> parts;
        for (int j = 0; j < kMaxParts; ++j) {
            const Vec2 c{0.15 + 0.7 * g.next(), 0.15 + 0.7 * g.next()};
            const Join join = j == 0 ? Join::add : Join(j % 3);
            const bool inv = j % 5 == 4;
            if (j % 2 == 0) {   // 8 brush parts a mask
                std::vector<Vec2> pts;
                for (int k = 0; k < 15; ++k) pts.push_back({std::clamp(c[0] + 0.02 * k * std::cos(j + i), 0.0, 1.0), std::clamp(c[1] + 0.015 * k, 0.0, 1.0)});
                parts.push_back(brush(pid++, {StrokeRef(stroke(pts, 0.03 + 0.05 * g.next(), 50, 80, 100))}));
            } else if (j % 4 == 1) {
                parts.push_back(linear(pid++, c, {c[0] + 0.2, c[1] - 0.1}, join, inv));
            } else {
                parts.push_back(radial(pid++, c, 0.1 + 0.1 * g.next(), 0.08, 30.0 * j, 0.5, join, inv));
            }
            parts.back().join = join, parts.back().invert = inv;
        }
        s.masks.push_back(mask(10 + i, std::move(parts), e, 50 + 7 * i));
    }
    check_masks(s.masks);
    const Mat3 f = mask_frame(s, uw, uh, false);
    Pipeline p(ctx, baked);
    p.set_input(scene(W, H), W, H);
    RenderSettings plain = s;
    plain.masks.clear();
    const std::vector<float> base = render_out(p, plain);
    std::vector<float> un;
    size_t un_bytes = 0;
    {
        MaskPlanes u(ctx, std::numeric_limits<size_t>::max());
        p.set_masks(&u, f, uw, uh);
        un = render_out(p, s);
        un_bytes = u.counters().plane_bytes;
        p.set_masks(nullptr, f, uw, uh);
    }
    MaskPlanes capped(ctx);
    p.set_masks(&capped, f, uw, uh);
    const std::vector<float> c1 = render_out(p, s);
    const size_t in_render = capped.counters().plane_bytes;
    capped.trim(s.masks);
    const size_t after_trim = capped.counters().plane_bytes;
    const std::vector<float> c2 = render_out(p, s);   // the freed planes baked again
    const size_t again = capped.counters().plane_bytes;
    std::printf("full_capped_same: planes uncapped %zu B, capped in the render %zu B, after trim %zu B (cap %zu), next render %zu B; "
                "capped = uncapped %d, after trim %d\n",
                un_bytes, in_render, after_trim, size_t(768) << 20, again, int(same_bits(c1, un)), int(same_bits(c2, un)));
    // mask speed T2: a render folds one mask at a time and keeps to the cap (it held every plane at once before)
    CHECK(un_bytes > (size_t(768) << 20) && in_render <= (size_t(768) << 20));
    CHECK(after_trim == in_render && again <= (size_t(768) << 20));
    CHECK(same_bits(c1, un) && same_bits(c2, un));
    CHECK(!same_bits(un, base));   // the masks changed the picture
    p.set_masks(nullptr, f, uw, uh);
}

// ---- moire (plan 25b task 3, P25b-R3..R10)

Vec3 aces_luma(const Baked& b) { return {b.aces.rgb_to_xyz.m[1][0], b.aces.rgb_to_xyz.m[1][1], b.aces.rgb_to_xyz.m[1][2]}; }

// test_scene_adjust's grating: luma . x = y0 flat, the colour waving along x with `period` px (luma . c = 0)
std::vector<float> grating(int w, int h, double period, Vec3 luma, double y0 = 0.18, double a = 0.02) {
    std::vector<float> v(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const double cs = a * std::cos(2 * std::numbers::pi * x / period);
            const double c[3] = {cs, -cs * luma[0] / luma[1], 0};
            for (int k = 0; k < 3; ++k) v[(size_t(y) * w + x) * 3 + k] = float(y0 + c[k]);
        }
    return v;
}

Mask moire_mask(int id, std::vector<MaskPart> parts, double moire, double amount = 100, const EditLayer& e = {}) {
    Mask m = mask(id, std::move(parts), e, amount);
    m.moire = moire;
    return m;
}

// a render's tap, empty (and a failed CHECK) when the render has none
std::vector<float> tap_of(const Pipeline::Result& r, const char* name) {
    const auto it = r.taps.find(name);
    if (it == r.taps.end()) {
        std::printf("  (no tap %s)\n", name);
        CHECK(it != r.taps.end());
        return {};
    }
    return it->second;
}

// w = amount / 100 . mask_value_cpu over a w x h picture with frame f (S of uw x uh): apply_moire_cpu's weight
std::vector<float> cpu_weight(const Mask& mk, int w, int h, const Mat3& f, int uw, int uh) {
    const CpuPlanes cp(mk, uw, uh);
    std::vector<float> wt(size_t(w) * h);
    for (int v = 0; v < h; ++v)
        for (int u = 0; u < w; ++u) {
            const Vec2 s = mask_frame_point(f, {(u + 0.5) / w, (v + 0.5) / h});
            wt[size_t(v) * size_t(w) + size_t(u)] = float(mk.amount / 100 * mask_value_cpu(mk, cp.set, s, double(uw) / uh));
        }
    return wt;
}

double max_abs(const std::vector<float>& x, const std::vector<float>& y) {
    if (x.size() != y.size() || x.empty()) return INFINITY;
    double w = 0;
    for (size_t i = 0; i < x.size(); ++i) w = std::max(w, double(std::abs(x[i] - y[i])));
    return w;
}

struct MProf {
    bool moire = false, blend = false;
    double moire_ms = 0;   // GPU ms of the scene_moire commands
};
MProf mprofile(gpu::Context& ctx) {
    MProf p;
    for (const gpu::ProfileRecord& r : ctx.take_profile()) {
        const bool mo = r.label.find("scene_moire/") != std::string::npos;
        p.moire = p.moire || mo;
        p.blend = p.blend || r.label.find("mask_blend") != std::string::npos;
        if (mo && r.gpu_ms > 0) p.moire_ms += r.gpu_ms;
    }
    return p;
}

// moire_zero_bits (Review Focus 4): with masks of moire 0 (a brush, a linear and a radial, each with a pointwise edit), with no masks and
// with a hidden moire 60 mask, the default film's render and the scene stage's (NR L 20, Sharpening 40, Defringe purple 8) equal this
// Task's BASE (440e763) bit for bit (hashes and device bytes measured there), and no scene_moire command is recorded
void moire_zero_bits(gpu::Context& ctx, const Baked& baked) {
    // [variant][case]: measured on BASE 440e763 before the implementation (task-3-report.md); the three masks' case again on plan 29
    // task 5 (the brush's stroke rule, decision 9, moves its hash; its scratch, 200 x 140 x 8 B, adds 224000 bytes); plan 31 task 8: halation
    // borrows develop's scratch, one image buffer less, 200 x 140 x 12 B = 336000 bytes
    // 2026-12-31 (owner-approved, spec item 149): the hashes with a film again, expose.comp being `precise`; the device bytes are unchanged
    constexpr uint64_t kHash[2][3] = {{0x09d3d427f0446907ull, 0xe026d364c05ef8b9ull, 0x09d3d427f0446907ull},
                                      {0x55e27c52480fd601ull, 0x4a8ed828c99fffeeull, 0x55e27c52480fd601ull}};
    constexpr uint64_t kBytes[2][3] = {{4212872 - 336000, 4438696 + 224000 - 336000, 4213480 - 336000},
                                       {4548872 - 336000, 4774696 + 224000 - 336000, 4549480 - 336000}};
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const Mask hidden = [] {
        Mask m = moire_mask(4, {radial(4, {0.5, 0.5}, 0.3, 0.2, 0, 0.5)}, 60, 100, edit_ab());
        m.show = false;
        return m;
    }();
    const std::vector<Mask> zeros = {mask(1, {brush(1, soft_strokes())}, edit_ab()), mask(2, {linear(2, {0.1, 0.2}, {0.6, 0.7})}, edit_ab(), 80),
                                     mask(3, {radial(3, {0.6, 0.4}, 0.25, 0.2, 10, 0.5)}, edit_ab(), 90)};
    const char* names[3] = {"no masks", "three moire-0 masks", "hidden moire 60"};
    for (int v = 0; v < 2; ++v) {
        RenderSettings s;
        if (v == 1) s.scene.nr_luminance = 20, s.sharpen.amount = 40, s.lens.defringe.purple = 8;
        for (int c = 0; c < 3; ++c) {
            const uint64_t b0 = ctx.counters().device_bytes;
            uint64_t hash = 0, bytes = 0;
            bool moire = true;
            {
                MaskPlanes mp(ctx);
                Pipeline p(ctx, baked);
                p.set_input(in, W, H);
                p.set_masks(&mp, f, W, H);
                RenderSettings sc = s;
                if (c == 1) sc.masks = zeros;
                if (c == 2) sc.masks = {hidden};
                ctx.take_profile();
                const std::vector<float> out = render_out(p, sc);
                moire = mprofile(ctx).moire;
                hash = fnv1a64(out);
                bytes = ctx.counters().device_bytes - b0;
            }
            std::printf("moire_zero_bits [%s, %s]: hash 0x%016llx (BASE 0x%016llx), device bytes %llu (BASE %llu), scene_moire %d\n",
                        v ? "scene stage" : "default", names[c], (unsigned long long)hash, (unsigned long long)kHash[v][c],
                        (unsigned long long)bytes, (unsigned long long)kBytes[v][c], int(moire));
            CHECK((!kRecordedHere || hash == kHash[v][c]) && bytes == kBytes[v][c] && !moire);
        }
    }
}

// moire_vs_cpu (Review Focus 5): a 512^2 grating (period 32) and one radial mask (moire 60, amount 70). The pass's result (rgb_scene with
// the scene stage on, NR L 20, whose input is the same render's rgb_scene at moire 0; rgb_moire with it off, whose input is the input)
// against apply_moire_cpu with w = 0.7 mask_value_cpu: max |d| <= 1e-4 [estimate]; where the pass's m is 0, the input's bits
void moire_vs_cpu(gpu::Context& ctx, const Baked& baked) {
    const int W = 512, H = 512;
    const Vec3 luma = aces_luma(baked);
    const std::vector<float> in = grating(W, H, 32, luma);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const Mask mk = moire_mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.25, 15, 0.6)}, 60, 70);
    Mask m0 = mk;
    m0.moire = 0;
    const std::vector<float> wt = cpu_weight(mk, W, H, f, W, H);
    struct Case {
        const char* name;
        bool stage;
        bool film;
    };
    for (const Case& cs : {Case{"scene stage on (NR L 20), film", true, true}, Case{"scene stage off, film", false, true},
                           Case{"scene stage off, film None", false, false}}) {
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        p.set_masks(&mp, f, W, H);
        RenderSettings s;
        if (!cs.film) s.film = "";
        if (cs.stage) s.scene.nr_luminance = 20;
        s.masks = {m0};
        p.configure(s);
        const Pipeline::Result r0 = p.render(in, W, H, true);
        s.masks = {mk};
        p.configure(s);
        const Pipeline::Result r1 = p.render(in, W, H, true);
        // stage on: the expected value compares after W/CALIBRATE, which holds only because those matrices keep luma and white
        const std::vector<float> x0 = cs.stage ? tap_of(r0, "rgb_scene") : in;
        const std::vector<float> got = tap_of(r1, cs.stage ? "rgb_scene" : "rgb_moire");
        const std::vector<float> m = tap_of(r1, "moire_m");
        std::vector<float> want = x0;
        if (want.size() == in.size()) apply_moire_cpu(want, W, H, wt, moire_sigma(mk.moire, 1), luma);
        const double worst = max_abs(got, want);
        size_t zero = 0, bad = 0, moved = 0;
        if (got.size() == in.size() && x0.size() == in.size() && m.size() == in.size())
            for (size_t i = 0; i < size_t(W) * H; ++i) {
                if (m[i] == 0.f) ++zero, bad += !bits_at(got, x0, i);
                else moved += !bits_at(got, x0, i);
            }
        std::printf("moire_vs_cpu [%s]: max |GPU - apply_moire_cpu| %.3g (limit 1e-4), m = 0 %zu px (%zu differ from the input), m > 0 "
                    "moved %zu px\n",
                    cs.name, worst, zero, bad, moved);
        CHECK(worst <= 1e-4 && zero > 0 && bad == 0 && moved > 0);
    }
}

// moire_m_is_view_m (Review Focus 1): under a crop, angle 5 and Transform vertical 20, the m the moire pass used (sub-tap moire_m: its first
// W x H floats) is the same render's mask_view(), bit for bit
void moire_m_is_view_m(gpu::Context& ctx, const Baked& baked) {
    const int uw = 900, uh = 600;
    RenderSettings s;
    s.film = "";
    s.geometry.cx = 0.48, s.geometry.cy = 0.52, s.geometry.w = 0.8, s.geometry.h = 0.75, s.geometry.angle = 5;
    s.transform.vertical = 20;
    const PxSize o = geometry_size(uw, uh, s.geometry);
    const Mat3 f = mask_frame(s, uw, uh, false);
    s.masks = {moire_mask(7, {linear(1, {0.2, 0.3}, {0.7, 0.6}), radial(2, {0.6, 0.45}, 0.2, 0.12, 25, 0.7),
                              brush(3, soft_strokes(), Join::subtract)}, 50, 80)};
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_masks(&mp, f, uw, uh);
    p.set_mask_view(7);
    p.configure(s);
    const size_t n = size_t(o.w) * size_t(o.h);
    std::vector<float> mt = tap_of(p.render(scene(o.w, o.h), o.w, o.h, true), "moire_m");
    if (mt.size() >= n) mt.resize(n);
    const std::vector<float> mv = view_m(ctx, p, n);
    double sum = 0;
    for (const float v : mv) sum += v;
    std::printf("moire_m_is_view_m: %dx%d, moire m = mask_view %d (mean m %.3f)\n", o.w, o.h, int(same_bits(mt, mv)), sum / double(n));
    CHECK(same_bits(mt, mv) && sum > 0);
}

// moire_only_brush (Review Focus 3, R7): a mask with identity adjustments, moire 80 and only a brush part (three strokes) renders without a
// throw, records no mask_blend, and under the strokes (m > 0.5) the colour energy of rgb_moire is below half the input's; the output moved
void moire_only_brush(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 256;
    const Vec3 luma = aces_luma(baked);
    const std::vector<float> in = grating(W, H, 32, luma);
    const std::vector<StrokeRef> three = {StrokeRef(stroke(wave({0.15, 0.3}, {0.85, 0.35}, 20, 0.03, 1.0), 0.08, 50, 100, 100)),
                                          StrokeRef(stroke(wave({0.2, 0.6}, {0.8, 0.55}, 20, 0.03, 1.5), 0.08, 50, 100, 100)),
                                          StrokeRef(stroke(wave({0.3, 0.8}, {0.7, 0.85}, 15, 0.02, 1.0), 0.06, 50, 100, 100))};
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
    RenderSettings s;
    s.film = "";
    p.configure(s);
    const std::vector<float> base = p.render(in, W, H).rgb_out;
    s.masks = {moire_mask(1, {brush(1, three)}, 80)};
    p.configure(s);
    bool threw = false;
    Pipeline::Result r;
    ctx.take_profile();
    try {
        r = p.render(in, W, H, true);
    } catch (const std::exception& e) {
        threw = true;
        std::printf("moire_only_brush: threw %s\n", e.what());
    }
    const MProf pr = mprofile(ctx);
    const std::vector<float> x = threw ? std::vector<float>{} : tap_of(r, "rgb_moire");
    const std::vector<float> m = threw ? std::vector<float>{} : tap_of(r, "moire_m");
    double e0 = 0, e1 = 0;
    size_t under = 0;
    if (x.size() == in.size() && m.size() == in.size())
        for (size_t i = 0; i < size_t(W) * H; ++i) {
            if (!(m[i] > 0.5f)) continue;
            ++under;
            for (const std::vector<float>* v : {&in, &x}) {
                const float* q = &(*v)[3 * i];
                const double y = luma[0] * q[0] + luma[1] * q[1] + luma[2] * q[2];
                for (int k = 0; k < 3; ++k) (v == &in ? e0 : e1) += (q[k] - y) * (q[k] - y);
            }
        }
    const bool moved = !threw && !same_bits(base, r.rgb_out);
    std::printf("moire_only_brush: threw %d, scene_moire %d, mask_blend %d, under the strokes %zu px, colour energy after / before %.3g, "
                "output moved %d\n",
                int(threw), int(pr.moire), int(pr.blend), under, e0 > 0 ? e1 / e0 : -1.0, int(moved));
    CHECK(!threw && pr.moire && !pr.blend && under > 0 && e1 < 0.5 * e0 && moved);
}

// moire_full_vs_preview (Review Focus 2): a 2048^2 grating at k = 1 and its 512^2 preview (set_input_downscaled, k = 4), film None, one
// radial mask (moire 60): the original boxed 4 x 4 against the preview, mean |d| <= 0.01 [estimate]
void moire_full_vs_preview(gpu::Context& ctx, const Baked& baked) {
    const int N = 2048, n = 512;
    RenderSettings s;
    s.film = "";
    const Mat3 f = mask_frame(s, N, N, false);
    MaskPlanes mp(ctx);
    Pipeline full(ctx, baked), prev(ctx, baked);
    full.set_input(grating(N, N, 32, aces_luma(baked)), N, N);
    prev.set_input_downscaled(full, n);
    for (Pipeline* q : {&full, &prev}) q->set_masks(&mp, f, N, N);
    const std::vector<float> plain = render_out(prev, s);
    s.masks = {moire_mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.3, 0, 0.5)}, 60)};
    const std::vector<float> big = render_out(full, s), small = render_out(prev, s);
    double sum = 0, change = 0;
    for (int v = 0; v < n; ++v)
        for (int u = 0; u < n; ++u)
            for (int c = 0; c < 3; ++c) {
                double a = 0;
                for (int y = 4 * v; y < 4 * v + 4; ++y)
                    for (int x = 4 * u; x < 4 * u + 4; ++x) a += big[(size_t(y) * N + size_t(x)) * 3 + size_t(c)];
                const size_t i = (size_t(v) * n + size_t(u)) * 3 + size_t(c);
                sum += std::abs(a / 16 - small[i]);
                change += std::abs(double(small[i]) - plain[i]);
            }
    const double mean = sum / (double(n) * n * 3);
    std::printf("moire_full_vs_preview: %dx%d boxed to %dx%d vs the preview (k 4): mean |d| %.4g (limit 0.01); the preview's own change by the "
                "moire mask %.4g\n",
                N, N, n, n, mean, change / (double(n) * n * 3));
    CHECK(mean <= 0.01 && change > 0);
}

// moire_film: on the default film (Portra 400 -> Endura) and in render_reduced_grain the moire mask changes the picture and records scene_moire
void moire_film(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 170, w2 = 128, h2 = 85;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    const std::vector<float> in = scene(W, H);
    p.set_input(in, W, H);
    p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
    RenderSettings s;
    const std::vector<float> base = render_out(p, s);
    std::vector<float> rbase(size_t(w2) * h2 * 3), rgot(rbase.size());
    p.render_reduced_grain(w2, h2, rbase);
    s.masks = {moire_mask(1, {radial(1, {0.5, 0.55}, 0.45, 0.35, 0, 0.5)}, 60)};
    ctx.take_profile();
    const std::vector<float> got = render_out(p, s);
    const bool scope = mprofile(ctx).moire;
    p.set_input(in, W, H);   // no K1 from render_gpu: the reduced render runs the pass itself
    p.render_reduced_grain(w2, h2, rgot);
    const bool rscope = mprofile(ctx).moire;
    std::printf("moire_film: render_gpu moved %d scene_moire %d; render_reduced_grain moved %d scene_moire %d\n", int(!same_bits(base, got)),
                int(scope), int(!same_bits(rbase, rgot)), int(rscope));
    CHECK(!same_bits(base, got) && scope && !same_bits(rbase, rgot) && rscope);
}

// moire_drag_keeps (plan 29 task 5 fix rounds 1, 2): on the default film, a drag frame (set_drag_lite) after one more stroke into a moire
// mask's brush part records no scene_moire (the held K2's moire is kept); the exact render right after that kept frame runs the pass and
// equals a new Pipeline's render bit for bit; after end_drag_keep (a Release) the first drag frame runs it again and the next one keeps;
// a Moire change runs it; a stroke into a mask with Exposure 1 is kept in its drag frame (no scene_mask_ev) and exact on the Release
// (owner 2026-12-21: masking and exposure are separate steps)
void moire_drag_keeps(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 170;
    const std::vector<float> in = scene(W, H);
    std::vector<StrokeRef> strokes = {StrokeRef(stroke(wave({0.15, 0.3}, {0.85, 0.35}, 20, 0.03, 1.0), 0.08, 50, 100, 100))};
    const auto with_stroke = [&](double y, double ev) {   // one more stroke; the mask with Moire 60 (ev 0) or Exposure ev (Moire 0)
        strokes.push_back(StrokeRef(stroke(wave({0.2, y}, {0.8, y + 0.05}, 20, 0.03, 1.5), 0.08, 50, 100, 100)));
        RenderSettings r;
        r.masks = {moire_mask(1, {brush(1, strokes)}, ev == 0 ? 60 : 0)};
        r.masks[0].exposure_ev = ev;
        return r;
    };
    const auto ran = [&](std::string_view label) {
        bool any = false;
        for (const gpu::ProfileRecord& r : ctx.take_profile()) any = any || r.label.find(label) != std::string::npos;
        return any;
    };
    RenderSettings s;
    s.masks = {moire_mask(1, {brush(1, strokes)}, 60)};
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_input(in, W, H);
    p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
    p.set_drag_lite(true);
    render_out(p, s);   // the drag's first frame: K2 with this moire
    s = with_stroke(0.6, 0);
    ctx.take_profile();
    render_out(p, s);
    const bool kept = !ran("scene_moire/");
    p.set_drag_lite(false);
    const std::vector<float> exact = render_out(p, s);   // straight after the kept frame: the stale K2 -> the exact one
    const bool exact_runs = ran("scene_moire/");
    MaskPlanes mq(ctx);
    Pipeline q(ctx, baked);
    q.set_input(in, W, H);
    q.set_masks(&mq, mask_frame(s, W, H, false), W, H);
    const bool same = same_bits(exact, render_out(q, s));
    p.end_drag_keep();   // a Release
    p.set_drag_lite(true);
    s = with_stroke(0.45, 0);
    ctx.take_profile();
    render_out(p, s);
    const bool first_runs = ran("scene_moire/");
    s = with_stroke(0.5, 0);
    render_out(p, s);
    const bool then_kept = !ran("scene_moire/");
    RenderSettings s2 = s;
    s2.masks[0].moire = 70;
    render_out(p, s2);
    const bool moire_runs = ran("scene_moire/");
    s = with_stroke(0.7, 1);
    render_out(p, s);   // the Exposure mask's first frame
    s = with_stroke(0.75, 1);
    ctx.take_profile();
    render_out(p, s);
    const bool ev_kept = !ran("scene_mask_ev");   // owner 2026-12-21: masking and exposure are separate steps: kept like a moire mask
    p.set_drag_lite(false);
    ctx.take_profile();
    const std::vector<float> ev_exact = render_out(p, s);   // the Release: exact, the Exposure pass runs with the new parts
    const bool ev_exact_runs = ran("scene_mask_ev");
    MaskPlanes mr(ctx);
    Pipeline r(ctx, baked);
    r.set_input(in, W, H);
    r.set_masks(&mr, mask_frame(s, W, H, false), W, H);
    const bool ev_same = same_bits(ev_exact, render_out(r, s));
    std::printf("moire_drag_keeps: a stroke's drag frame kept the moire %d; the exact render after it ran it %d and = a new Pipeline %d; "
                "after a Release the first frame ran it %d, the next kept %d; the Moire change ran it %d; an Exposure mask's stroke "
                "kept (no scene_mask_ev) %d, exact on the Release: ran %d, = a new Pipeline %d\n",
                int(kept), int(exact_runs), int(same), int(first_runs), int(then_kept), int(moire_runs), int(ev_kept), int(ev_exact_runs),
                int(ev_same));
    CHECK(kept && exact_runs && same && first_runs && then_kept && moire_runs && ev_kept && ev_exact_runs && ev_same);
}

Mask moire_a() { return moire_mask(1, {radial(1, {0.4, 0.5}, 0.3, 0.25, 0, 0.6), brush(11, soft_strokes())}, 60, 70); }
Mask moire_b() { return moire_mask(2, {linear(2, {0.2, 0.2}, {0.8, 0.8})}, 8); }   // sigma 2.56: the FIR

// moire_twice (R14): the same render twice (render() sets the input again: no cache) and a new Pipeline's are bit for bit the same; scene
// stage on (NR L 20, Sharpening 40), two moire masks, the default film
void moire_twice(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 170;
    const std::vector<float> in = scene(W, H);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    RenderSettings s;
    s.scene.nr_luminance = 20, s.sharpen.amount = 40;
    s.masks = {moire_a(), moire_b()};
    MaskPlanes mp(ctx);
    std::vector<std::vector<float>> outs;
    Pipeline p(ctx, baked), q(ctx, baked);
    for (Pipeline* x : {&p, &q}) {
        x->set_masks(&mp, f, W, H);
        x->configure(s);
    }
    outs.push_back(p.render(in, W, H).rgb_out);
    outs.push_back(p.render(in, W, H).rgb_out);
    outs.push_back(q.render(in, W, H).rgb_out);
    std::printf("moire_twice: twice same %d, new Pipeline same %d\n", int(same_bits(outs[0], outs[1])), int(same_bits(outs[0], outs[2])));
    CHECK(same_bits(outs[0], outs[1]) && same_bits(outs[0], outs[2]));
}

// moire_two_masks: two moire masks (A radial + brush, moire 60 amount 70, the IIR; B linear, moire 8, the FIR) in either order, each equal to
// apply_moire_cpu in that order (1e-4) on rgb_moire (film None, scene stage off)
void moire_two_masks(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 256;
    const Vec3 luma = aces_luma(baked);
    const std::vector<float> in = grating(W, H, 32, luma);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const Mask A = moire_a(), B = moire_b();
    const std::vector<float> wa = cpu_weight(A, W, H, f, W, H), wb = cpu_weight(B, W, H, f, W, H);
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_masks(&mp, f, W, H);
    RenderSettings s;
    s.film = "";
    std::vector<float> got[2];
    double worst[2];
    for (int k = 0; k < 2; ++k) {
        s.masks = k == 0 ? std::vector<Mask>{A, B} : std::vector<Mask>{B, A};
        p.configure(s);
        got[k] = tap_of(p.render(in, W, H, true), "rgb_moire");
        std::vector<float> want = in;
        for (int j = 0; j < 2; ++j) {
            const bool a = (k == 0) == (j == 0);
            apply_moire_cpu(want, W, H, a ? wa : wb, moire_sigma((a ? A : B).moire, 1), luma);
        }
        worst[k] = max_abs(got[k], want);
    }
    std::printf("moire_two_masks: A then B vs CPU %.3g, B then A vs CPU %.3g (limit 1e-4), the two orders apart %.3g\n", worst[0], worst[1],
                max_abs(got[0], got[1]));
    CHECK(worst[0] <= 1e-4 && worst[1] <= 1e-4);
}

// moire_time (Step 4): the scene_moire GPU ms of one mask (radial + brush, moire 60, sigma 19.2: the IIR) at 1024^2 and 3000 x 2000
// [estimate: a preview's size], film None; the second render of each (the planes stamped). A record, not a gate (about 2.5 ms [estimate]).
void moire_time(gpu::Context& ctx, const Baked& baked) {
    for (const auto [W, H] : {std::pair{1024, 1024}, std::pair{3000, 2000}}) {
        RenderSettings s;
        s.film = "";
        s.masks = {moire_mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.25, 0, 0.5), brush(2, soft_strokes())}, 60)};
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        p.set_input(std::vector<float>(size_t(W) * H * 3, 0.18f), W, H);
        p.set_masks(&mp, mask_frame(s, W, H, false), W, H);
        render_out(p, s);
        std::vector<double> ms;
        bool ran = true;
        for (int i = 0; i < 5; ++i) {
            ctx.take_profile();   // film None has no stage cache: every render runs the pass
            render_out(p, s);
            const MProf pr = mprofile(ctx);
            ran = ran && pr.moire;
            ms.push_back(pr.moire_ms);
        }
        std::sort(ms.begin(), ms.end());
        std::printf("moire_time: one mask %dx%d scene_moire %.3f ms (GPU, median of 5; min %.3f, max %.3f)\n", W, H, ms[2], ms[0], ms[4]);
        CHECK(ran);
    }
}

// ---- a mask's Exposure before the film (plan 29 task 5b)

// the last renders' profile: a scope whose label holds `name` ran ("expose/": a label starting with it, not print_expose/)
bool scope_ran(gpu::Context& ctx, std::string_view name) {
    bool ran = false;
    for (const gpu::ProfileRecord& r : ctx.take_profile())
        ran = ran || (name == "expose/" ? r.label.starts_with(name) : r.label.find(name) != std::string::npos);
    return ran;
}

// mask_ev_zero_same: masks of exposure 0 (a brush and a linear with a pointwise edit, a radial with moire 60) give the bits and the device
// bytes of the code without the Exposure feature (the brush stroke rule and its 200 x 140 x 8 B = 224000 byte scratch included), on the
// default film, with the scene stage (NR L 20, Sharpening 40, Dehaze 20) and on film None; no scene_mask_ev command runs; on the film a
// mask's post-film edit after it is a K2 hit (no expose: not in K1's key)
void mask_ev_zero_same(gpu::Context& ctx, const Baked& baked) {
    // measured on 53c689b (plan 29 task 5's tip, before the Exposure feature) by the same three renders; the numbers on the code with
    // the feature are equal, which is the proof that Exposure 0 leaves the picture and the device bytes as they were (plan 31 task 8: with a
    // film one image buffer less, 336000 bytes, as in moire_zero_bits; 2026-12-24: film None holds a second tone table, 4096 floats, for
    // picture files)
    // 2026-12-31 (owner-approved, spec item 149): the hashes with a film again, expose.comp being `precise`; the device bytes are unchanged
    constexpr uint64_t kHash[3] = {0x2d35a58e96e295a1ull, 0x2d2a612b2b2cbdbcull, 0xff0641aef429c60bull};
    constexpr uint64_t kBytes[3] = {4438088 + 224000 - 336000, 4935240 + 224000 - 336000, 2264796 + 224000 + 16384};
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const std::vector<Mask> zeros = {mask(1, {brush(1, soft_strokes())}, edit_ab()), mask(2, {linear(2, {0.1, 0.2}, {0.6, 0.7})}, edit_ab(), 80),
                                     moire_mask(3, {radial(3, {0.6, 0.4}, 0.25, 0.2, 10, 0.5)}, 60, 90)};
    const char* names[3] = {"default film", "scene stage", "film None"};
    for (int c = 0; c < 3; ++c) {
        RenderSettings s;
        if (c == 1) s.scene.nr_luminance = 20, s.sharpen.amount = 40, s.scene.dehaze = 20;
        if (c == 2) s.film = "";
        s.masks = zeros;
        const uint64_t b0 = ctx.counters().device_bytes;
        uint64_t hash = 0, bytes = 0;
        bool ev = true, expose = true;
        {
            MaskPlanes mp(ctx);
            Pipeline p(ctx, baked);
            p.set_input(in, W, H);
            p.set_masks(&mp, f, W, H);
            ctx.take_profile();
            hash = fnv1a64(render_out(p, s));
            bytes = ctx.counters().device_bytes - b0;
            ev = scope_ran(ctx, "scene_mask_ev");
            s.masks[0].edit.contrast = -20;
            render_out(p, s);
            expose = scope_ran(ctx, "expose/");
        }
        std::printf("mask_ev_zero_same [%s]: hash 0x%016llx (BASE 0x%016llx), device bytes %llu (BASE %llu), scene_mask_ev %d, a mask edit "
                    "after it exposes %d\n",
                    names[c], (unsigned long long)hash, (unsigned long long)kHash[c], (unsigned long long)bytes,
                    (unsigned long long)kBytes[c], int(ev), int(expose));
        CHECK((!kRecordedHere || hash == kHash[c]) && bytes == kBytes[c] && !ev && (c == 2 || !expose));
    }
}

Mask ev_mask(int id, std::vector<MaskPart> parts, double ev, double amount = 100) {
    Mask m = mask(id, std::move(parts), {}, amount);
    m.exposure_ev = ev;
    return m;
}

// mask_ev_plus_one: on the default film, a mask of Exposure +1 whose m is 1 on the whole picture (a radial of radius 1, feather 0) gives
// the film exposure (log_e_film) of the global Exposure +1 render: max |d| <= 1e-4 [estimate: float rounding of the gain's place].
// Moving the mask's Exposure to +0.5 misses K1 (expose runs again) and changes the picture; back to +1 gives the first bits.
void mask_ev_plus_one(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_input(in, W, H);
    p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
    RenderSettings g;
    g.auto_exposure = false;
    g.exposure_ev = 1;
    p.configure(g);
    const std::vector<float> want = tap_of(p.render(in, W, H, true), "log_e_film");
    RenderSettings s;
    s.auto_exposure = false;
    s.masks = {ev_mask(1, {radial(1, {0.5, 0.5}, 1, 1, 0, 0)}, 1)};
    p.configure(s);
    const Pipeline::Result r = p.render(in, W, H, true);
    const std::vector<float> got = tap_of(r, "log_e_film");
    const std::vector<float> lit = tap_of(r, "rgb_mask_ev");
    const double worst = max_abs(got, want);
    double twice = lit.size() == in.size() ? 0 : INFINITY;   // max |light - 2 x input| / |2 x input|
    for (size_t i = 0; i < lit.size() && lit.size() == in.size(); ++i)
        twice = std::max(twice, std::abs(lit[i] - 2.0 * in[i]) / std::max(2.0 * std::abs(in[i]), 1e-6));
    const std::vector<float> a = render_out(p, s);
    ctx.take_profile();
    s.masks[0].exposure_ev = 0.5;
    const std::vector<float> b = render_out(p, s);
    const bool half_exposes = scope_ran(ctx, "expose/");
    s.masks[0].exposure_ev = 1;
    const std::vector<float> c = render_out(p, s);
    std::printf("mask_ev_plus_one: log_e_film max |mask +1 - global +1| %.3g (limit 1e-4), the light after the pass vs 2 x input max "
                "relative %.3g (limit 1e-6); +0.5 exposes again %d, differs %d, back to +1 same %d\n",
                worst, twice, int(half_exposes), int(!same_bits(a, b)), int(same_bits(a, c)));
    CHECK(worst <= 1e-4 && twice <= 1e-6 && half_exposes && !same_bits(a, b) && same_bits(a, c));
}

// mask_ev_outside_untouched: a linear mask (full left of x = 0.3, none right of x = 0.5; Exposure -1.5, amount 70). The light after the pass
// (rgb_mask_ev) right of x = 0.52 is the bits of that light without the pass (the input, or the scene stage's rgb_scene at Exposure 0); every
// pixel is x 2^(-1.5 . 0.7 . mask_value_cpu) within 1e-5 relative [estimate: exp2's and m's float error]. On the film with the scene stage off
// and on (NR L 20), and on film None.
void mask_ev_outside_untouched(gpu::Context& ctx, const Baked& baked) {
    const int W = 256, H = 160;
    const std::vector<float> in = scene(W, H);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const Mask mk = ev_mask(1, {linear(1, {0.3, 0.5}, {0.5, 0.5})}, -1.5, 70);
    Mask m0 = mk;
    m0.exposure_ev = 0;
    const CpuPlanes cp(mk, W, H);
    struct Case {
        const char* name;
        bool stage, film;
    };
    for (const Case& cs : {Case{"film, scene stage off", false, true}, Case{"film, scene stage on (NR L 20)", true, true},
                           Case{"film None", false, false}}) {
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        p.set_masks(&mp, f, W, H);
        RenderSettings s;
        if (!cs.film) s.film = "";
        if (cs.stage) s.scene.nr_luminance = 20;
        s.masks = {m0};
        p.configure(s);
        const std::vector<float> x0 = cs.stage ? tap_of(p.render(in, W, H, true), "rgb_scene") : in;
        s.masks = {mk};
        p.configure(s);
        const std::vector<float> got = tap_of(p.render(in, W, H, true), "rgb_mask_ev");
        size_t outside = 0, bad = 0;
        double worst = got.size() == in.size() && x0.size() == in.size() ? 0 : INFINITY;
        for (int v = 0; v < H && std::isfinite(worst); ++v)
            for (int u = 0; u < W; ++u) {
                const size_t i = size_t(v) * W + size_t(u);
                if ((u + 0.5) / W > 0.52) ++outside, bad += !bits_at(got, x0, i);
                const double m = mask_value_cpu(mk, cp.set, mask_frame_point(f, {(u + 0.5) / W, (v + 0.5) / H}), double(W) / H);
                const double k = std::exp2(mk.exposure_ev * mk.amount / 100 * m);
                for (size_t c = 0; c < 3; ++c) {
                    const double want = x0[3 * i + c] * k;
                    worst = std::max(worst, std::abs(got[3 * i + c] - want) / std::max(std::abs(want), 1e-6));
                }
            }
        std::printf("mask_ev_outside_untouched [%s]: outside %zu px, %zu differ from the light without the pass; vs CPU max relative %.3g "
                    "(limit 1e-5)\n",
                    cs.name, outside, bad, worst);
        CHECK(outside > 0 && bad == 0 && worst <= 1e-5);
    }
}

// mask_ev_hidden: a mask of Exposure +2 that is hidden, or at amount 0, renders the bits of no masks on the film and on film None, records
// no scene_mask_ev; shown, it changes the picture and records it
void mask_ev_hidden(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    for (const char* film : {"kodak_portra_400", ""}) {
        MaskPlanes mp(ctx);
        Pipeline p(ctx, baked);
        p.set_input(in, W, H);
        p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
        RenderSettings s;
        s.film = film;
        const std::vector<float> none = render_out(p, s);
        Mask m = ev_mask(1, {radial(1, {0.5, 0.5}, 0.3, 0.2, 0, 0.5)}, 2);
        m.show = false;
        s.masks = {m};
        ctx.take_profile();
        const std::vector<float> hidden = render_out(p, s);
        const bool ev_hidden = scope_ran(ctx, "scene_mask_ev");
        s.masks[0].show = true;
        s.masks[0].amount = 0;
        const std::vector<float> zero = render_out(p, s);
        const bool ev_zero = scope_ran(ctx, "scene_mask_ev");
        s.masks[0].amount = 100;
        const std::vector<float> shown = render_out(p, s);
        const bool ev_shown = scope_ran(ctx, "scene_mask_ev");
        std::printf("mask_ev_hidden [%s]: hidden = no masks %d (scene_mask_ev %d), amount 0 = no masks %d (%d), shown differs %d (%d)\n",
                    *film ? film : "film None", int(same_bits(none, hidden)), int(ev_hidden), int(same_bits(none, zero)), int(ev_zero),
                    int(!same_bits(none, shown)), int(ev_shown));
        CHECK(same_bits(none, hidden) && !ev_hidden && same_bits(none, zero) && !ev_zero && !same_bits(none, shown) && ev_shown);
    }
}

// mask_ev_brush_only (task 5b review M1): a mask of ONE brush part whose only change is its Exposure (no edit: mask_runs is false) still
// gets its plane and renders: the pass runs, the light changes where the strokes are and nowhere else, the picture differs from no masks
// (the `&& !ev` in the brush-plane check of Pipeline's mask setup)
void mask_ev_brush_only(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_input(in, W, H);
    p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
    RenderSettings s;
    const std::vector<float> none = render_out(p, s);
    s.masks = {ev_mask(1, {brush(1, soft_strokes())}, 1)};
    p.configure(s);
    ctx.take_profile();
    const Pipeline::Result r = p.render(in, W, H, true);
    const bool ran = scope_ran(ctx, "scene_mask_ev");
    const std::vector<float> lit = tap_of(r, "rgb_mask_ev");
    size_t raised = 0, changed = 0;
    bool never_below = lit.size() == in.size();
    for (size_t i = 0; i < lit.size() && lit.size() == in.size(); ++i) {
        raised += lit[i] > in[i] * 1.0001f;
        changed += lit[i] != in[i];
        never_below = never_below && lit[i] >= in[i];
    }
    const std::vector<float> got = render_out(p, s);
    std::printf("mask_ev_brush_only: scene_mask_ev ran %d, %zu of %zu values raised (%zu changed, never below the input %d), differs from no masks %d\n",
                int(ran), raised, in.size(), changed, int(never_below), int(!same_bits(none, got)));
    CHECK(ran && raised > 0 && raised < in.size() && never_below && !same_bits(none, got));
}

// mask_ev_parts (task 5b review M2): a mask with Exposure -1.5 (amount 70) whose parts are a radial (add), a brush (subtract) and an inverted
// linear (intersect): the light after the pass is x 2^(-1.5 . 0.7 . mask_value_cpu) of the input within 1e-3 relative [estimate: the brush
// plane's float error through exp2], and the same parts with the brush ADDED are far from it (the subtract and the intersect are really used)
void mask_ev_parts(gpu::Context& ctx, const Baked& baked) {
    const int W = 200, H = 140;
    const std::vector<float> in = scene(W, H);
    const Mat3 f = mask_frame(RenderSettings{}, W, H, false);
    const Mask mk = ev_mask(1, {radial(1, {0.55, 0.5}, 0.4, 0.3, 0, 0.6), brush(2, soft_strokes(), Join::subtract),
                                linear(3, {0.9, 0.1}, {0.4, 0.5}, Join::intersect, true)},
                            -1.5, 70);
    Mask added = mk;
    added.parts[1].join = Join::add;
    const CpuPlanes cp(mk, W, H);
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_masks(&mp, f, W, H);
    RenderSettings s;
    s.masks = {mk};
    p.configure(s);
    const std::vector<float> got = tap_of(p.render(in, W, H, true), "rgb_mask_ev");
    double worst = got.size() == in.size() ? 0 : INFINITY, carve = 0;
    size_t touched = 0, untouched = 0;
    for (int v = 0; v < H && std::isfinite(worst); ++v)
        for (int u = 0; u < W; ++u) {
            const size_t i = size_t(v) * W + size_t(u);
            const Vec2 pt = mask_frame_point(f, {(u + 0.5) / W, (v + 0.5) / H});
            const double m = mask_value_cpu(mk, cp.set, pt, double(W) / H);
            const double ma = mask_value_cpu(added, cp.set, pt, double(W) / H);
            touched += m > 0.5, untouched += m == 0;
            for (size_t c = 0; c < 3; ++c) {
                const double want = in[3 * i + c] * std::exp2(mk.exposure_ev * mk.amount / 100 * m);
                const double other = in[3 * i + c] * std::exp2(mk.exposure_ev * mk.amount / 100 * ma);
                worst = std::max(worst, std::abs(got[3 * i + c] - want) / std::max(std::abs(want), 1e-6));
                carve = std::max(carve, std::abs(got[3 * i + c] - other) / std::max(std::abs(other), 1e-6));
            }
        }
    std::printf("mask_ev_parts: max relative to the CPU formula %.3g (limit 1e-3), brush added instead: %.3g (needs > 0.05), %zu texels m > 0.5, %zu m = 0\n",
                worst, carve, touched, untouched);
    CHECK(worst <= 1e-3 && carve > 0.05 && touched > 0 && untouched > 0);
}

// mask_ev_time (Task 5's drag numbers): drag frames (set_drag_lite) on a 1500 x 1000 preview with the default film and one brush mask
// (a Contrast edit). The wall ms of a frame that changes only the mask's Contrast (K2 / KX hit) against one that changes its Exposure
// (K1 miss: from the film's expose on). Median of 5 each. A record, not a gate.
void mask_ev_time(gpu::Context& ctx, const Baked& baked) {
    const int W = 1500, H = 1000;
    MaskPlanes mp(ctx);
    Pipeline p(ctx, baked);
    p.set_input(scene(W, H), W, H);
    p.set_masks(&mp, mask_frame(RenderSettings{}, W, H, false), W, H);
    p.set_drag_lite(true);
    RenderSettings s;
    EditLayer e;
    e.contrast = 20;
    s.masks = {mask(1, {brush(1, soft_strokes())}, e)};
    s.masks[0].exposure_ev = 0.5;
    render_out(p, s);
    double ms[2][5];
    for (int kind = 0; kind < 2; ++kind)
        for (int i = 0; i < 5; ++i) {
            if (kind == 0) s.masks[0].edit.contrast = 21 + i;
            else s.masks[0].exposure_ev = 0.6 + 0.1 * i;
            const auto t0 = std::chrono::steady_clock::now();
            render_out(p, s);
            ms[kind][i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
    for (auto& row : ms) std::sort(std::begin(row), std::end(row));
    ctx.take_profile();
    std::printf("mask_ev_time: %dx%d drag frame, mask Contrast change %.1f ms, mask Exposure change %.1f ms (wall, median of 5)\n", W, H,
                ms[0][2], ms[1][2]);
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        gpu_vs_cpu(ctx);
        edge_cases(ctx);
        rebake_same(ctx);
        prefix_rule(ctx);
        cpu_gpu_match(ctx);   // plan 29 task 5
        stroke_prefix(ctx);
        erase_edge_speed(ctx);
        undo_rebake(ctx);
        lru_cap(ctx);
        size_rule(ctx);
        freed(ctx);
        photo_change(ctx);
        {   // apply (plan 24 task 5)
            const Baked baked = load_baked(data_root());
            ctx.set_profiling(true);   // the mask_* scopes and their GPU ms
            no_mask_bits(ctx, baked);
            k0_k1(ctx, baked);
            vs_cpu_m(ctx, baked);
            order(ctx, baked);
            placement(ctx, baked);
            hidden_skipped(ctx, baked);
            mask_follows_crop(ctx, baked);
            full_vs_preview(ctx, baked);
            lens_toggle(ctx, baked);
            reduced_grain(ctx, baked);
            curve_in_mask(ctx, baked);
            planes_over_cap(ctx, baked);
            full_capped_same(ctx, baked);
            // moire (plan 25b task 3)
            moire_zero_bits(ctx, baked);
            moire_vs_cpu(ctx, baked);
            moire_m_is_view_m(ctx, baked);
            moire_only_brush(ctx, baked);
            moire_full_vs_preview(ctx, baked);
            moire_film(ctx, baked);
            moire_drag_keeps(ctx, baked);
            moire_twice(ctx, baked);
            moire_two_masks(ctx, baked);
            moire_time(ctx, baked);
            // a mask's Exposure before the film (plan 29 task 5b)
            mask_ev_zero_same(ctx, baked);
            mask_ev_plus_one(ctx, baked);
            mask_ev_outside_untouched(ctx, baked);
            mask_ev_hidden(ctx, baked);
            mask_ev_brush_only(ctx, baked);
            mask_ev_parts(ctx, baked);
            mask_ev_time(ctx, baked);
            ctx.set_profiling(false);
        }
        std::printf("validation errors %u\n", ctx.validation_errors());
        CHECK(ctx.validation_errors() == 0);
    } catch (const std::exception& e) {
        std::cerr << "threw: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
