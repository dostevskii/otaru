// render_geometry (plan 15c task 3, P15c-R2, R10; release, LABELS gui, one CC0 sample): the geometry on the render thread's host input,
// one RenderThread in one process, its canvas a window that is never shown (the view is minimised). argv: the CC0 RAW, a scratch
// folder under the build tree (the exports; the files made here are removed by exact name).
//   1  identity geometry: the Release's full output is the one an own Pipeline makes (set_input, render_gpu()): the pre-15c path
//   2  turn 1, a 0.6 x 0.5 crop, 5 degrees: the output is geometry_size and equals an own Pipeline fed apply_geometry's picture and
//      the pixel size film * 1000 / uncropped long side (and not the one without it)
//   3  border black: the render keeps that size (the border goes around it, in the app); film None: the same size
//   4  Export Original: geometry_size; Long Edge 1000: the long edge 1000 and the crop's shape
//   5  crop mode (View geometry): the screen's render is turned_size, an Export is still geometry_size, and the screen is turned_size again
//   6  Thumb: the open photo's (the screen's input, and another geometry's in crop mode) and another photo's: the crop's shape
//   7  the Release of 2 again after all that: the same output
//   8  mask_frame_job: a Release with masks, in normal and crop mode, is an own Pipeline's with set_masks_of (the 3 x 3 of the geometry / view_geometry,
//      the photo's full upright size)
#ifdef _WIN32
#include <windows.h>
#else
#include "mcp/system.hpp"   // HiddenWindow: a Metal layer of no window
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/controls.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/render_thread.hpp"
#include "app/thumbs.hpp"
#include "engine/geometry.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/lens.hpp"
#include "engine/mask.hpp"
#include "engine/mask_planes.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {

void pump() {
#ifdef _WIN32
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
#endif
}

template <class Pred>
bool wait_for(Pred done, int seconds = 300) {
    const auto end = Clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        pump();
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct Got {
    std::mutex mu;
    std::vector<std::vector<float>> full;   // the read-back full output of each Load, Release and rendered Export, in order
    std::vector<JobKind> kinds;
    std::vector<ThumbImage> thumbs;
    std::vector<CardImage> cards;
    std::vector<ExportDone> exports;
};

#ifdef _WIN32
LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_render_geometry <CC0 RAW> <scratch folder>\n");
        return 2;
    }
    if (!claim_selftest_lock()) {   // one OTARU GPU test at a time
        std::fprintf(stderr, "render_geometry: another OTARU self-test holds the lock\n");
        return 1;
    }
    const fs::path file = argv[1], scratch = argv[2];
    fs::create_directories(scratch);

#ifdef _WIN32
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"otaru_test_render_geometry";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"OTARU render_geometry", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600,
                                nullptr, nullptr, wc.hInstance, nullptr);   // never shown
#else
    const otaru::mcp::HiddenWindow window;
    const uintptr_t hwnd = window.native;
#endif
    CHECK(hwnd);
    if (!hwnd) return check_result();

    Got got;
    RenderEvents ev;
    ev.frame = [](const FrameTimes&) {};
    ev.unshown = [] {};
    ev.status = [](const std::wstring& t) { std::fprintf(stderr, "render_geometry: status: %s\n", std::string(t.begin(), t.end()).c_str()); };
    ev.export_started = [] {};
    ev.export_done = [&](const ExportDone& d) {
        std::lock_guard lk(got.mu);
        got.exports.push_back(d);
    };
    ev.navigator = [](const NavImage&) {};
    ev.scope = [](const ScopeData&) {};
    ev.card = [&](const CardImage& c) {
        std::lock_guard lk(got.mu);
        got.cards.push_back(c);
    };
    ev.thumb = [&](const ThumbImage& t) {
        std::lock_guard lk(got.mu);
        got.thumbs.push_back(t);
    };
    auto rt = std::make_unique<RenderThread>(reinterpret_cast<uintptr_t>(hwnd), std::move(ev), false);
    rt->on_full_pixels = [&](JobKind k, std::span<const float> px) {
        std::lock_guard lk(got.mu);
        got.kinds.push_back(k);
        got.full.emplace_back(px.begin(), px.end());
    };
    CHECK(wait_for([&] { return rt->ready() || rt->finished(); }, 60) && rt->ready());
    if (!rt->ready()) return check_result();
    {   // minimised: no job presents anything
        Job v;
        v.kind = JobKind::View;
        v.view.minimised = true;
        rt->post(v);
    }

    auto photo = std::make_shared<LoadedPhoto>();
    photo->path = file;
    photo->image = raw::decode_as_shot(file);
    const raw::LinearImage& im = photo->image;
    const std::vector<float> imf = raw::aces_floats(im);
    const int W = im.width, H = im.height, source_long = std::max(W, H);
    const Baked& baked = rt->baked();
    RenderSettings base = app_default_settings();
    base.film = "kodak_portra_400";
    base.auto_exposure = true;
    base.ae_ev = meter_ae(ae_preview(imf, W, H, baked.aces_to_prophoto), base.film, base.camera_filter, baked, data_dir());
    const Geometry g1{1, false, 5, 0.5, 0.5, 0.6, 0.5};
    const PxSize want = geometry_size(W, H, g1), turned = turned_size(W, H, g1);
    std::printf("render_geometry: %s %dx%d geometry_size %dx%d turned %dx%d\n", file.filename().string().c_str(), W, H, want.w, want.h,
                turned.w, turned.h);

    const uint64_t gen = 1;
    const auto count = [&] {
        std::lock_guard lk(got.mu);
        return got.full.size();
    };
    const auto last = [&] {
        std::lock_guard lk(got.mu);
        return got.full.back();
    };
    const auto post_wait = [&](Job j) {   // a Load or a Release; waits for its full output
        j.generation = gen;
        const size_t n = count();
        rt->post(j);
        return wait_for([&] {   // its own output, not the late one of an Export before it
            std::lock_guard lk(got.mu);
            return got.full.size() > n && got.kinds.back() == j.kind;
        });
    };
    const auto load = [&](const RenderSettings& s, bool crop_mode = false) {
        Job j;
        j.kind = JobKind::Load;
        j.settings = s;
        j.photo = photo;
        j.crop_mode = crop_mode;
        return post_wait(j);
    };
    const auto release = [&](const RenderSettings& s, bool crop_mode = false) {
        Job j;
        j.kind = JobKind::Release;
        j.settings = s;
        j.crop_mode = crop_mode;
        return post_wait(j);
    };
    // what an own Pipeline renders: the input through the lens (plan 20: the CC0 Olympus has lens values, one resample with the geometry) or
    // apply_geometry (neither for the identity without a lens) with the pixel size the app passes
    gpu::Context ctx(false);
    Pipeline own(ctx, baked);
    const auto own_render = [&](const RenderSettings& s, bool with_pixel_size) {
        own.configure(s);
        const Geometry& g = s.geometry;
        const std::optional<LensMap> map = lens_map(im.lens, s.lens, W, H);
        if (!map && g.identity()) {
            own.set_input(imf, W, H, im.as_shot_xy);
            own.render_gpu();
        } else {
            const PxSize o = geometry_size(W, H, g);
            own.set_input(map ? apply_lens_geometry(Samples<float>{imf}, W, H, &*map, g, s.transform)
                              : apply_geometry<float>(imf, W, H, 3, g),
                          o.w, o.h, im.as_shot_xy);
            own.render_gpu(with_pixel_size && !g.identity() ? pixel_size_um(s.film_format_mm, W, H) : 0);
        }
        std::vector<float> out(size_t(own.width()) * own.height() * 3);
        own.read_output(out);
        return out;
    };
    const auto size_is = [&](const std::vector<float>& px, int w, int h) { return px.size() == size_t(w) * size_t(h) * 3; };

    // 1 identity
    CHECK(load(base));
    const std::vector<float> id_px = last();
    CHECK(size_is(id_px, W, H));
    CHECK(id_px == own_render(base, true));

    // 2 the crop
    RenderSettings s1 = base;
    s1.geometry = g1;
    CHECK(release(s1));
    const std::vector<float> crop_px = last();
    CHECK(size_is(crop_px, want.w, want.h));
    CHECK(crop_px == own_render(s1, true));
    CHECK(crop_px != own_render(s1, false));   // the pixel size is part of the render: the grain is the frame's, not the crop's

    // 3 the border, and film None
    {
        RenderSettings s = s1;
        s.marks.border.style = "black";
        CHECK(release(s));
        CHECK(size_is(last(), want.w, want.h));   // the border goes around the render, not into it
        RenderSettings none = s1;
        none.film = "";
        CHECK(release(none));
        CHECK(size_is(last(), want.w, want.h));
    }

    // 4 export, in the sRGB JPEG: the file's size is the crop's; Long Edge 1000 keeps its shape
    const auto export_to = [&](const char* name, const ExportResize& resize, const RenderSettings& s) {
        Job j;
        j.kind = JobKind::Export;
        j.generation = gen;
        j.settings = s;
        j.export_path = scratch / name;
        j.resize = resize;   // keep_grain left false (plan 16b task 3b fix round 1, I1): Long Edge 1000 is the writer's plain reduce
        fs::remove(j.export_path);
        {
            std::lock_guard lk(got.mu);
            got.exports.clear();
        }
        rt->post(j);
        const bool done = wait_for([&] {
            std::lock_guard lk(got.mu);
            return !got.exports.empty();
        });
        raw::Preview jpg;
        if (done && got.exports.back().error.empty()) jpg = raw::read_jpeg(j.export_path);
        fs::remove(j.export_path);
        return std::pair{done, jpg};
    };
    {
        raw::ComApartment com;
        const auto [d0, original] = export_to("rg_original.jpg", ExportResize{}, s1);
        CHECK(d0 && original.width == want.w && original.height == want.h);
        ExportResize edge;
        edge.mode = ResizeMode::LongEdge;
        edge.edge = 1000;
        const auto [d1, small] = export_to("rg_edge1000.jpg", edge, s1);
        CHECK(d1 && std::max(small.width, small.height) == 1000);
        const double shape = double(want.w) / want.h;
        CHECK(small.width > 0 && std::abs(double(small.width) / small.height - shape) < 0.01);
        std::printf("render_geometry: export original %dx%d, long edge 1000 -> %dx%d\n", original.width, original.height, small.width, small.height);

        // plan 30 final review: a throw while the metadata is put together ends the export like any other error, and the next one works
        rt->export_meta_hook_for_test = [] { throw std::runtime_error("metadata hook"); };
        const auto [d_bad, none_written] = export_to("rg_meta_bad.jpg", ExportResize{}, s1);
        rt->export_meta_hook_for_test = {};
        {
            std::lock_guard lk(got.mu);
            CHECK(d_bad && !got.exports.empty() && got.exports.back().error.find(L"metadata hook") != std::wstring::npos);
        }
        CHECK(none_written.width == 0);
        const auto [d_next, next] = export_to("rg_meta_next.jpg", ExportResize{}, s1);
        CHECK(d_next && next.width == want.w);

        // 5 crop mode: the screen shows the turned picture; the export is the real geometry; the screen is the turned picture again
        CHECK(release(s1, true));
        CHECK(size_is(last(), turned.w, turned.h));
        const size_t before = count();
        const auto [d2, in_mode] = export_to("rg_cropmode.jpg", ExportResize{}, s1);
        CHECK(d2 && in_mode.width == want.w && in_mode.height == want.h);
        CHECK(wait_for([&] { return count() > before; }));
        CHECK(size_is(last(), turned.w, turned.h));
        // I2: a card of the real geometry is not made from the turned picture of crop mode (it fails, so the UI caches nothing); outside
        // crop mode it is made
        const auto card_of = [&](uint64_t key) {
            Job j;
            j.kind = JobKind::Card;
            j.generation = gen;
            j.settings = s1;
            j.card_w = 120, j.card_h = 100;
            j.card_key = key;
            size_t n;
            {
                std::lock_guard lk(got.mu);
                n = got.cards.size();
            }
            rt->post(j);
            if (!wait_for([&] {
                    std::lock_guard lk(got.mu);
                    return got.cards.size() > n;
                }))
                return CardImage{};
            std::lock_guard lk(got.mu);
            return got.cards[n];
        };
        const CardImage in_mode_card = card_of(41);
        CHECK(in_mode_card.failed && in_mode_card.key == 41 && in_mode_card.width == 0);
        // a View that ends crop mode makes the screen's picture through the real geometry again
        {
            Job v;
            v.kind = JobKind::View;
            v.generation = gen;
            v.view.minimised = true;
            v.crop_mode = false;
            rt->post(v);
        }
        CHECK(release(s1));
        CHECK(last() == crop_px);   // no trace of the crop mode, the export or the thumbs below
        const CardImage card = card_of(42);
        CHECK(!card.failed && card.key == 42 && card.width == 120 && card.height == 100);

        // 6 thumbnails: the crop's shape (404 wide for a portrait, else the long side 404)
        const auto thumb_of = [&](Job j) {
            j.kind = JobKind::Thumb;
            size_t n;
            {
                std::lock_guard lk(got.mu);
                n = got.thumbs.size();
            }
            rt->post(j);
            if (!wait_for([&] {
                    std::lock_guard lk(got.mu);
                    return got.thumbs.size() > n;
                }))
                return ThumbImage{};
            std::lock_guard lk(got.mu);
            return got.thumbs[n];
        };
        const double side = ThumbCache::long_side(want.w, want.h);
        const double tw = want.w * side / std::max(want.w, want.h), th = want.h * side / std::max(want.w, want.h);
        const auto shaped = [&](const ThumbImage& t) {   // the crop's shape (+-1 px), whatever its size
            return !t.failed && t.width > 0 && std::abs(t.width - t.height * double(want.w) / want.h) <= 1.5 &&
                   t.bgra.size() == size_t(t.width) * t.height * 4;
        };
        const auto long_side = [&](const ThumbImage& t) { return std::max(t.width, t.height); };
        Job open;
        open.generation = gen;
        open.settings = s1;
        open.thumb_key = 1;
        const ThumbImage t_open = thumb_of(open);   // the screen's input has this geometry: made from it
        CHECK(shaped(t_open) && std::abs(t_open.width - tw) <= 1.0 && std::abs(t_open.height - th) <= 1.0);
        auto reduced = std::make_shared<LoadedPhoto>();
        reduced->path = file;
        reduced->image = reduce_aces(im, ThumbCache::kLongSide);
        Job other;
        other.settings = s1;
        other.photo = reduced;
        other.thumb_source_long_side = source_long;
        other.thumb_key = 2;
        const ThumbImage t_other = thumb_of(other);
        CHECK(shaped(t_other));
        CHECK(release(s1, true));   // crop mode again: the open photo's thumbnail is made from the photo reduced through the geometry
        const ThumbImage t_mode = thumb_of(open);
        CHECK(shaped(t_mode) && std::abs(t_mode.width - t_open.width) <= 1 && std::abs(t_mode.height - t_open.height) <= 1);
        std::printf("render_geometry: thumbs open %dx%d, other %dx%d, crop mode %dx%d (want %.1f x %.1f)\n", t_open.width, t_open.height,
                    t_other.width, t_other.height, t_mode.width, t_mode.height, tw, th);
        // the same picture from the three routes: the mean difference of the 8-bit codes is small
        const auto mean_diff = [](const ThumbImage& a, const ThumbImage& b) {
            if (a.width != b.width || a.height != b.height) return 255.0;
            double sum = 0;
            for (size_t i = 0; i < a.bgra.size(); ++i) sum += std::abs(int(a.bgra[i]) - int(b.bgra[i]));
            return sum / double(a.bgra.size());
        };
        const ThumbImage same = t_mode.width == t_open.width && t_mode.height == t_open.height ? t_mode : ThumbImage{};
        std::printf("render_geometry: thumb mean |diff| open vs crop mode %.2f (long sides %d, %d, other photo's %d)\n", mean_diff(t_open, same),
                    long_side(t_open), long_side(t_mode), long_side(t_other));
        CHECK(mean_diff(t_open, same) < 4);
    }

    // 7 the crop's Release once more (crop mode left): the same output as at 2
    CHECK(release(s1));
    CHECK(last() == crop_px);

    // 8 mask_frame_job (plan 24 task 13, P24-R3, Review Focus 1): a Release with masks is the render an own Pipeline makes with set_masks_of on the
    // input's geometry: outside crop mode mask_frame of the settings' geometry, in crop mode (uncropped_view) of view_geometry, both with the photo's FULL
    // upright size (LoadedPhoto::upright(), R3), not the output's; a wrong size or a wrong view flag makes another picture (the checks are not blind)
    {
        const std::array<int, 2> up = photo->upright();
        CHECK(up[0] == W && up[1] == H);
        // lens correction off: own_masked here has no lens (the CC0 Olympus has lens values, so the app's default settings warp the screen's input)
        RenderSettings sn = s1;
        sn.lens.profile = false;
        sn.lens.ca = false;
        RenderSettings sm = sn;
        Mask m;
        m.id = 1;
        m.edit.contrast = 40;
        MaskPart lin;
        lin.id = 1;
        lin.kind = PartKind::linear;
        lin.a = {0.2, 0.3};
        lin.b = {0.8, 0.7};
        MaskPart rad;
        rad.id = 2;
        rad.kind = PartKind::radial;
        rad.join = Join::subtract;
        rad.centre = {0.35, 0.4};
        rad.rx = 0.2;
        rad.ry = 0.12;
        m.parts = {lin, rad};
        sm.masks = {m};
        MaskPlanes planes(ctx);
        const auto own_masked = [&](const RenderSettings& s, const Geometry& in_geo, int uw, int uh, bool uncropped) {
            own.configure(s);
            const PxSize o = geometry_size(W, H, in_geo);
            own.set_input(apply_geometry<float>(imf, W, H, 3, in_geo), o.w, o.h, im.as_shot_xy);
            set_masks_of(own, &planes, s, uw, uh, uncropped);
            own.render_gpu(pixel_size_um(s.film_format_mm, W, H));
            std::vector<float> out(size_t(own.width()) * own.height() * 3);
            own.read_output(out);
            return out;
        };
        const Geometry view = view_geometry(sn.geometry);
        CHECK(release(sn, true));   // the harness first: crop mode without masks is the own render through the view geometry
        CHECK(last() == own_masked(sn, view, up[0], up[1], true));
        CHECK(release(sn));
        const std::vector<float> plain = last();
        CHECK(plain == own_masked(sn, sn.geometry, up[0], up[1], false));
        CHECK(release(sm));
        const std::vector<float> normal = last();
        CHECK(size_is(normal, want.w, want.h));
        CHECK(normal == own_masked(sm, sm.geometry, up[0], up[1], false));
        CHECK(normal != plain);                                                    // the masks act
        CHECK(normal != own_masked(sm, sm.geometry, want.w, want.h, false));       // the output's size is not the upright size
        CHECK(normal != own_masked(sm, sm.geometry, up[0], up[1], true));          // nor the view's frame
        CHECK(release(sm, true));
        const std::vector<float> in_crop_mode = last();
        CHECK(size_is(in_crop_mode, turned.w, turned.h));
        CHECK(in_crop_mode == own_masked(sm, view, up[0], up[1], true));
        CHECK(in_crop_mode != own_masked(sm, view, up[0], up[1], false));
        CHECK(in_crop_mode != own_masked(sm, view, turned.w, turned.h, true));
        CHECK(release(s1));
        CHECK(last() == crop_px);   // no trace of the masks
    }
    CHECK(rt->gpu_stats().validation_errors == 0);

    rt->stop();
    CHECK(wait_for([&] { return rt->finished(); }, 60));
    rt.reset();
#ifdef _WIN32
    DestroyWindow(hwnd);
#endif
    pump();
    std::error_code ec;
    fs::remove(scratch, ec);   // only when empty
    std::printf("render_geometry: %s\n", check_result() == 0 ? "PASS" : "FAIL");
    return check_result();
}
