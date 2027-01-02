// thumb_route (plan 14b task 1, P14b-R3, R4; release, LABELS slow, CC0 samples only): the film thumbnail's two render
// routes on one RenderThread in one process, its canvas a window that is never shown (nothing is presented: the view is
// minimised). Per photo (argv: the CC0 RAWs; the largest by read_info last):
//   A, the open route: Load the photo, then Thumb jobs with photo null -> bgra A
//   B, the reduced route: reduce_aces(decode_as_shot(file), ThumbCache::long_side) as Job::photo, thumb_source_long_side the full long side -> bgra B
//      (a photo whose lens acts: reduce_aces_warped, warp then reduce as A does, LoadedPhoto::warped set; plan 20 final suites)
//   both with Portra 400 and the app's auto exposure on, ae_ev = meter_ae of the full decode's ae_preview_of with the lens (the same for both).
// gate 1 (FAILS above it): the mean over the photos of the per-photo mean dE00(A, B) <= 0.5, the per-pixel max <= 2.0 (sRGB
//   8 bit, D65 Lab, display_metrics' de2000)
// gate 2 (printed): each route's median of 20 Thumb jobs' wall time, job taken -> ThumbImage posted (frame log start -> canvas)
// gate 3 (FAILS above it): |meter_ae(ae_preview_of(reduced, lens)) - meter_ae(ae_preview_of(full, lens))| per photo, max <= 0.1 EV
// gate 4: a Release rendered before and after 50 Thumb jobs of other photos gives the same full output hash
// gate 5 (printed): gpu_stats() with the largest photo loaded before any Thumb, and again after all of them
// and: a Thumb of an open photo not loaded, and one that throws, each answer 0x0 failed; the next Thumb still works; a Thumb
// posted while a Load runs, with a Drag posted after it, runs after the Drag.
#ifdef _WIN32
#include <windows.h>
#else
#include "mcp/system.hpp"   // HiddenWindow: a Metal layer of no window
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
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
#include "engine/paths.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"
#include "tests/display_metrics.hpp"

using namespace otaru;
using namespace otaru::app;
using Clock = std::chrono::steady_clock;

namespace {

double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

void pump() {
#ifdef _WIN32
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
#endif
}

// The window thread keeps processing messages while it waits (the swapchain is made and destroyed on the GPU thread).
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
    std::vector<ThumbImage> thumbs;
    std::vector<uint64_t> full_hash;   // on_full_pixels of each Release
    std::vector<float> full;           // the last one's pixels
    size_t thumb_count() {
        std::lock_guard lk(mu);
        return thumbs.size();
    }
    ThumbImage thumb(size_t i) {
        std::lock_guard lk(mu);
        return thumbs.at(i);
    }
};

uint64_t fnv(std::span<const float> px) {
    uint64_t h = 1469598103934665603ull;
    const auto* b = reinterpret_cast<const unsigned char*>(px.data());
    for (size_t i = 0; i < px.size_bytes(); ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

void lab(const uint8_t* bgra, double out[3]) {   // sRGB 8 bit -> D65 Lab
    double l[3];
    for (int c = 0; c < 3; ++c) {
        const double v = bgra[2 - c] / 255.0;
        l[c] = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    }
    const double X = 0.4124564 * l[0] + 0.3575761 * l[1] + 0.1804375 * l[2];
    const double Y = 0.2126729 * l[0] + 0.7151522 * l[1] + 0.0721750 * l[2];
    const double Z = 0.0193339 * l[0] + 0.1191920 * l[1] + 0.9503041 * l[2];
    const auto f = [](double t) { return t > 216.0 / 24389 ? std::cbrt(t) : (24389.0 / 27 * t + 16) / 116; };
    const double fx = f(X / 0.95047), fy = f(Y), fz = f(Z / 1.08883);
    out[0] = 116 * fy - 16, out[1] = 500 * (fx - fy), out[2] = 200 * (fy - fz);
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[v.size() / 2];
}

#ifdef _WIN32
LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_thumb_route <CC0 RAW>...\n");
        return 2;
    }
    if (!claim_selftest_lock()) {   // one OTARU GPU test at a time
        std::fprintf(stderr, "thumb_route: another OTARU self-test holds the lock\n");
        return 1;
    }
    const bool marks_only = std::string(argv[1]) == "--marks";   // made-up photos alone (ctest thumb_marks)
    std::vector<std::filesystem::path> files(argv + (marks_only ? 2 : 1), argv + argc);
    std::stable_sort(files.begin(), files.end(), [](const auto& a, const auto& b) {   // the largest last (gate 5)
        const raw::RawInfo ia = raw::read_info(a), ib = raw::read_info(b);
        return int64_t(ia.width) * ia.height < int64_t(ib.width) * ib.height;
    });

#ifdef _WIN32
    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"otaru_test_thumb_route";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"OTARU thumb_route", WS_OVERLAPPEDWINDOW, 0, 0, 800, 600,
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
    ev.status = [](const std::wstring& t) { std::fprintf(stderr, "thumb_route: status: %s\n", std::string(t.begin(), t.end()).c_str()); };
    ev.export_started = [] {};
    ev.export_done = [](const ExportDone&) {};
    ev.navigator = [](const NavImage&) {};
    ev.scope = [](const ScopeData&) {};
    ev.card = [](const CardImage&) {};
    ev.thumb = [&](const ThumbImage& t) {
        std::lock_guard lk(got.mu);
        got.thumbs.push_back(t);
    };
    auto rt = std::make_unique<RenderThread>(reinterpret_cast<uintptr_t>(hwnd), std::move(ev), false);
    rt->log_thumbs = true;   // the route's frames are read below; the app never logs Thumb jobs
    rt->on_full_pixels = [&](JobKind k, std::span<const float> px) {
        if (k != JobKind::Release) return;
        std::lock_guard lk(got.mu);
        got.full_hash.push_back(fnv(px));
        got.full.assign(px.begin(), px.end());
    };
    CHECK(wait_for([&] { return rt->ready() || rt->finished(); }, 60) && rt->ready());
    if (!rt->ready()) return check_result();
    {   // minimised: no job presents anything
        Job v;
        v.kind = JobKind::View;
        v.view.minimised = true;
        rt->post(v);
    }
    const auto frames_of = [&](JobKind k, uint64_t gen) {
        std::vector<FrameTimes> out;
        for (const FrameTimes& f : rt->frames())
            if (f.kind == k && f.generation == gen) out.push_back(f);
        return out;
    };
    const auto load = [&](uint64_t gen, std::shared_ptr<const LoadedPhoto> p, const RenderSettings& s) {
        Job j;
        j.kind = JobKind::Load;
        j.generation = gen;
        j.settings = s;
        j.photo = std::move(p);
        rt->post(j);
        return wait_for([&] { return !frames_of(JobKind::Load, gen).empty(); });
    };
    const auto thumb_frames = [&] {
        size_t n = 0;
        for (const FrameTimes& f : rt->frames()) n += f.kind == JobKind::Thumb;
        return n;
    };
    const auto thumb = [&](Job j) {   // posts a Thumb and waits for its answer and its frame log entry (logged after it)
        j.kind = JobKind::Thumb;
        const size_t n = got.thumb_count(), nf = thumb_frames();
        rt->post(j);
        if (!wait_for([&] { return got.thumb_count() > n && thumb_frames() > nf; })) return ThumbImage{};
        return got.thumb(n);
    };
    const auto last_thumb_ms = [&] {
        const std::vector<FrameTimes> log = rt->frames();
        for (auto it = log.rbegin(); it != log.rend(); ++it)
            if (it->kind == JobKind::Thumb) return ms(it->canvas - it->start);
        return -1.0;
    };
    const Baked& baked = rt->baked();
    RenderSettings base = app_default_settings();
    base.film = "kodak_portra_400";
    base.auto_exposure = true;   // the app's switch on (spec 6 item 76)
    const auto decode = [&](const std::filesystem::path& f) {
        auto p = std::make_shared<LoadedPhoto>();
        p->path = f;
        p->image = raw::decode_as_shot(f);
        return std::shared_ptr<const LoadedPhoto>(std::move(p));
    };
    // the app's metering (ensure_ae_preview, the loader, post_thumb_reduced): ae_preview_of with the lens, so a lens photo's full decode is
    // metered lens-corrected as its warped reduced copy is (plan 20b: the Fujifilm vignetting gain moved the bare preview 0.11 EV)
    const auto metered = [&](const raw::LinearImage& im) {
        return meter_ae(ae_preview_of(im, baked.aces_to_prophoto, base.lens), base.film, base.camera_filter, baked, data_dir());
    };

    uint64_t gen = 0;
    // A Drag and a Release of the loaded photo, so the preview pipeline is made in a logged job (gpu_stats is taken after
    // each logged job; the idle warm-up after a Load is none)
    const auto screen = [&](const RenderSettings& s) {
        Job d;
        d.kind = JobKind::Drag;
        d.generation = gen;
        d.settings = s;
        d.settings.exposure_ev += 0.1;
        Job r = d;
        r.kind = JobKind::Release;
        r.settings = s;
        const size_t n = frames_of(JobKind::Release, gen).size();
        rt->post(d);
        rt->post(r);
        return wait_for([&] { return frames_of(JobKind::Release, gen).size() > n; });
    };
    // marks: the light leak and the date of a thumbnail are the full render's, on both routes, for a landscape photo and for portrait ones
    // turned either way (owner 2026-12-31: a portrait photo's leak came from another side in the filmstrip)
    if (marks_only) {
        for (const int flip : {0, 5, 6}) {
            auto p = std::make_shared<LoadedPhoto>();
            const int w = flip ? 640 : 960, h = flip ? 960 : 640;
            p->image.width = w, p->image.height = h, p->image.flip = flip;
            p->image.rgb.assign(size_t(w) * size_t(h) * 3, 0.02f);
            const std::string taken = "2025:08:20 10:11:12";
            raw::ExifTag date;
            date.id = 0x9003, date.type = 2;
            date.raw.assign(taken.begin(), taken.end());
            p->image.exif = {date};
            RenderSettings s = base;
            s.auto_exposure = false;
            s.stochastic_effects = false;
            s.marks.leak = {true, "roll_end", 1.0, 1.0, 3};
            s.marks.stamp.active = true;
            s.marks.stamp.size = 3;
            CHECK(load(++gen, p, s));
            CHECK(screen(s));
            Job open;
            open.generation = gen;
            open.settings = s;
            Job other;
            other.settings = s;
            other.thumb_source_long_side = 960;
            auto small = std::make_shared<LoadedPhoto>();
            small->image = reduce_aces(p->image, ThumbCache::long_side(w, h));
            other.photo = small;
            for (const Job& j : {open, other}) {
                const ThumbImage t = thumb(j);
                CHECK(!t.failed && t.width > 0);
                if (t.failed || t.width <= 0) continue;
                constexpr int N = 12;   // the means of N x N fields
                double worst = 0, lo = 255, hi = 0;
                std::lock_guard lk(got.mu);
                for (int f = 0; f < N * N; ++f) {
                    const auto mean = [&](int W, int H, auto value) {
                        double sum = 0;
                        int n = 0;
                        for (int y = f / N * H / N; y < (f / N + 1) * H / N; ++y)
                            for (int x = f % N * W / N; x < (f % N + 1) * W / N; ++x) sum += value(size_t(y) * size_t(W) + size_t(x)), ++n;
                        return sum / n;
                    };
                    const double a = mean(w, h, [&](size_t i) { return std::clamp(double(got.full[i * 3]), 0.0, 1.0) * 255; });
                    const double b = mean(t.width, t.height, [&](size_t i) { return double(t.bgra[i * 4 + 2]); });
                    worst = std::max(worst, std::abs(a - b)), lo = std::min(lo, a), hi = std::max(hi, a);
                }
                std::printf("thumb_marks: flip %d, %s: fields %.0f to %.0f, thumbnail against the full render %.1f at most (<= 8)\n", flip,
                            j.photo ? "reduced" : "open", lo, hi, worst);
                CHECK(hi - lo > 80 && worst <= 8);
            }
        }
        rt->stop();
        CHECK(wait_for([&] { return rt->finished(); }, 60));
        rt.reset();
#ifdef _WIN32
        DestroyWindow(hwnd);
#endif
        return check_result();
    }
    // gate 5's first number: the largest photo loaded, dragged and released, no Thumb yet
    RenderThread::GpuStats without;
    {
        auto p = decode(files.back());
        RenderSettings s = base;
        s.ae_ev = metered(p->image);
        CHECK(load(++gen, p, s));
        CHECK(screen(s));
        without = rt->gpu_stats();
    }

    std::vector<double> means, maxes, ae_diffs;
    std::vector<std::shared_ptr<const LoadedPhoto>> reduced;
    std::vector<int> source_longs;
    for (const auto& file : files) {
        auto full = decode(file);
        const raw::LinearImage& im = full->image;
        const int source_long = std::max(im.width, im.height);
        RenderSettings s = base;
        const double ae_full = metered(im);
        s.ae_ev = ae_full;
        auto red = std::make_shared<LoadedPhoto>();
        red->path = file;
        const auto r0 = Clock::now();
        if (std::optional<WarpedImage> w = reduce_aces_warped(im, ThumbCache::long_side(im.width, im.height), s.geometry, s.lens, Transform{})) {   // a lens photo: warp, then reduce
            red->image = std::move(w->image);
            red->warped = w->made;
        } else {
            red->image = reduce_aces(im, ThumbCache::long_side(im.width, im.height));
        }
        const double reduce_ms = ms(Clock::now() - r0);
        const double ae_red = metered(red->image);
        reduced.push_back(red);
        source_longs.push_back(source_long);

        CHECK(load(++gen, full, s));
        std::vector<double> ta, tb;
        ThumbImage a, b;
        for (int i = 0; i < 20; ++i) {
            Job j;
            j.generation = gen;
            j.settings = s;
            j.thumb_key = 1;
            a = thumb(j);
            ta.push_back(last_thumb_ms());
        }
        for (int i = 0; i < 20; ++i) {
            Job j;
            j.settings = s;
            j.photo = red;
            j.thumb_source_long_side = source_long;
            j.thumb_key = 2;
            b = thumb(j);
            tb.push_back(last_thumb_ms());
        }
        CHECK(!a.failed && !b.failed && a.key == 1 && b.key == 2 && a.generation == gen && b.generation == 0);
        CHECK(a.width == red->image.width && a.height == red->image.height);
        CHECK(a.width == b.width && a.height == b.height && a.bgra.size() == size_t(a.width) * a.height * 4);
        double sum = 0, mx = 0;
        bool alpha = true;
        if (a.width > 0 && a.width == b.width && a.height == b.height) {
            for (size_t i = 0; i < a.bgra.size(); i += 4) {
                double la[3], lb[3];
                lab(&a.bgra[i], la);
                lab(&b.bgra[i], lb);
                const double d = dm::de2000(la, lb);
                sum += d;
                mx = std::max(mx, d);
                alpha = alpha && a.bgra[i + 3] == 255 && b.bgra[i + 3] == 255;
            }
            sum /= double(a.width) * a.height;
        }
        CHECK(alpha);
        means.push_back(sum);
        maxes.push_back(mx);
        ae_diffs.push_back(std::abs(ae_red - ae_full));
        std::printf("thumb_route: %s full %dx%d thumb %dx%d | dE00 mean %.4f max %.4f | ms open median %.2f (first %.2f), reduced "
                    "median %.2f (first %.2f), reduce_aces %.1f | ae full %+.4f reduced %+.4f diff %.4f\n",
                    file.filename().string().c_str(), im.width, im.height, a.width, a.height, sum, mx, median(ta), ta.front(),
                    median(tb), tb.front(), reduce_ms, ae_full, ae_red, std::abs(ae_red - ae_full));
        std::fflush(stdout);
    }
    double mean_all = 0;
    for (double m : means) mean_all += m;
    mean_all /= double(std::max<size_t>(1, means.size()));
    const double max_all = maxes.empty() ? 0 : *std::max_element(maxes.begin(), maxes.end());
    const double ae_max = ae_diffs.empty() ? 0 : *std::max_element(ae_diffs.begin(), ae_diffs.end());
    std::printf("thumb_route: gate 1: dE00 mean over %zu photos %.4f (<= 0.5), max %.4f (<= 2.0)\n", means.size(), mean_all, max_all);
    std::printf("thumb_route: gate 3: AE |reduced - full| max %.4f EV (<= 0.1)\n", ae_max);
    CHECK(mean_all <= 0.5);
    CHECK(max_all <= 2.0);
    CHECK(ae_max <= 0.1);

    // gate 5's second number: the largest photo was the loop's last, its Thumbs made; dragged and released as before
    CHECK(screen(frames_of(JobKind::Load, gen).back().settings));
    const RenderThread::GpuStats with = rt->gpu_stats();
    std::printf("thumb_route: gate 5: budget_usage_mib without Thumb %.1f, with %.1f (+%.1f); device_peak_mib %.1f, %.1f; "
                "validation errors %u\n",
                without.budget_usage_mib, with.budget_usage_mib, with.budget_usage_mib - without.budget_usage_mib,
                without.device_peak_mib, with.device_peak_mib, with.validation_errors);

    // gate 4: Release S2 after a render of S, 50 Thumbs of other photos, Release S2 again after a render of S
    {
        {
            std::lock_guard lk(got.mu);
            got.full_hash.clear();   // the Releases of screen()
        }
        const std::vector<FrameTimes> loads = frames_of(JobKind::Load, gen);
        const RenderSettings s1 = loads.back().settings;   // what the last Load rendered
        RenderSettings s2 = s1;
        s2.exposure_ev += 0.3;
        const auto release = [&](const RenderSettings& rs) {
            const size_t n = frames_of(JobKind::Release, gen).size();
            Job j;
            j.kind = JobKind::Release;
            j.generation = gen;
            j.settings = rs;
            rt->post(j);
            return wait_for([&] { return frames_of(JobKind::Release, gen).size() > n; });
        };
        CHECK(release(s2));
        int ok = 0;
        for (int i = 0; i < 50; ++i) {
            Job j;
            j.settings = s1;
            const size_t k = size_t(i) % (reduced.size() - 1);   // the other photos (the last is the loaded one)
            j.photo = reduced[k];
            j.thumb_source_long_side = source_longs[k];
            ok += thumb(j).width > 0;
        }
        CHECK_EQ(ok, 50);
        CHECK(release(s1));
        CHECK(release(s2));
        std::lock_guard lk(got.mu);
        CHECK(got.full_hash.size() == 3);
        if (got.full_hash.size() == 3) {
            CHECK(got.full_hash[0] == got.full_hash[2]);
            CHECK(got.full_hash[0] != got.full_hash[1]);
            std::printf("thumb_route: gate 4: Release hash before %016llx, after 50 Thumbs %016llx\n",
                        (unsigned long long)got.full_hash[0], (unsigned long long)got.full_hash[2]);
        }
    }

    // failures: an open photo not loaded; a throw; the next one works
    {
        Job j;
        j.generation = gen + 100;   // not posted as a Load: not the loaded photo
        j.settings = base;
        j.thumb_key = 7;
        const ThumbImage t = thumb(j);
        CHECK(t.failed && t.width == 0 && t.height == 0 && t.bgra.empty() && t.key == 7 && t.generation == gen + 100);
        Job bad;
        bad.settings = base;
        bad.settings.film = "no_such_film";
        bad.photo = reduced.front();
        bad.thumb_source_long_side = source_longs.front();
        bad.thumb_key = 8;
        const ThumbImage tb = thumb(bad);
        CHECK(tb.failed && tb.width == 0 && tb.bgra.empty() && tb.key == 8);
        Job next = bad;
        next.settings = base;
        next.thumb_key = 9;
        const ThumbImage tn = thumb(next);
        CHECK(!tn.failed && tn.width > 0 && tn.key == 9);
        Job open;
        open.generation = gen;
        open.settings = base;
        open.thumb_key = 10;
        const ThumbImage to = thumb(open);
        CHECK(!to.failed && to.width > 0 && to.key == 10);
    }
    // a Thumb waits for a Drag posted after it (both posted while a Load runs)
    {
        const std::vector<FrameTimes> loads = frames_of(JobKind::Load, gen);
        const RenderSettings s = loads.back().settings;
        auto again = decode(files.back());
        const uint64_t g2 = ++gen;
        const size_t n = got.thumb_count();
        Job l;
        l.kind = JobKind::Load;
        l.generation = g2;
        l.settings = s;
        l.photo = again;
        Job t;
        t.kind = JobKind::Thumb;
        t.generation = g2;
        t.settings = s;
        t.thumb_key = 11;
        Job d;
        d.kind = JobKind::Drag;
        d.generation = g2;
        d.settings = s;
        d.settings.exposure_ev += 0.1;
        rt->post(l);
        rt->post(t);
        rt->post(d);
        CHECK(wait_for([&] { return got.thumb_count() > n && !frames_of(JobKind::Thumb, g2).empty(); }));
        const std::vector<FrameTimes> lf = frames_of(JobKind::Load, g2), df = frames_of(JobKind::Drag, g2),
                                      tf = frames_of(JobKind::Thumb, g2);
        CHECK(lf.size() == 1 && df.size() == 1 && tf.size() == 1);
        if (lf.size() == 1 && df.size() == 1 && tf.size() == 1) {
            CHECK(lf[0].start < df[0].start && df[0].start < tf[0].start);
            CHECK(!got.thumb(n).failed && got.thumb(n).key == 11);
        }
    }

    // plan 21 (Review Focus 5): the same twelve photos with a transform on, the same two routes and the same limits as gate 1: the open photo's
    // (the full input made through the transform, area-averaged by the thumbs pipeline) against the reduced copy of reduce_aces_warped (warped at
    // the photo's own resolution, then reduced). The first transform is tests/settings/transform_v30.json's (Vertical -30), the second gate adds
    // Rotate 3 and Scale 110 (a corner of the photo leaves the frame: the empty areas are 0 in both routes).
    {
        Transform t_v30;
        t_v30.vertical = -30;
        Transform t_rs;
        t_rs.rotate = 3;
        t_rs.scale = 110;
        for (const auto& [name, t] : {std::pair<const char*, Transform>{"transform_v30", t_v30}, std::pair<const char*, Transform>{"transform_rotate3_scale110", t_rs}}) {
            std::vector<double> t_means, t_maxes;
            for (const auto& file : files) {
                auto full = decode(file);
                const raw::LinearImage& im = full->image;
                const int source_long = std::max(im.width, im.height);
                RenderSettings s = base;
                s.ae_ev = metered(im);
                s.transform = t;
                auto red = std::make_shared<LoadedPhoto>();
                red->path = file;
                std::optional<WarpedImage> w = reduce_aces_warped(im, ThumbCache::long_side(im.width, im.height), s.geometry, s.lens, s.transform);
                CHECK(w.has_value());
                if (!w) continue;
                red->image = std::move(w->image);
                red->warped = w->made;
                CHECK(load(++gen, full, s));
                Job ja;
                ja.generation = gen;
                ja.settings = s;
                ja.thumb_key = 1;
                const ThumbImage a = thumb(ja);
                Job jb;
                jb.settings = s;
                jb.photo = red;
                jb.thumb_source_long_side = source_long;
                jb.thumb_key = 2;
                const ThumbImage b = thumb(jb);
                CHECK(!a.failed && !b.failed && a.width == b.width && a.height == b.height && a.width > 0);
                double sum = 0, mx = 0;
                if (a.width > 0 && a.width == b.width && a.height == b.height) {
                    for (size_t i = 0; i < a.bgra.size(); i += 4) {
                        double la[3], lb[3];
                        lab(&a.bgra[i], la);
                        lab(&b.bgra[i], lb);
                        const double d = dm::de2000(la, lb);
                        sum += d;
                        mx = std::max(mx, d);
                    }
                    sum /= double(a.width) * a.height;
                }
                t_means.push_back(sum);
                t_maxes.push_back(mx);
                std::printf("thumb_route: %s %s dE00 mean %.4f max %.4f\n", name, file.filename().string().c_str(), sum, mx);
                std::fflush(stdout);
            }
            double t_mean = 0;
            for (double m : t_means) t_mean += m;
            t_mean /= double(std::max<size_t>(1, t_means.size()));
            const double t_max = t_maxes.empty() ? 0 : *std::max_element(t_maxes.begin(), t_maxes.end());
            std::printf("thumb_route: gate %s: dE00 mean over %zu photos %.4f (<= 0.5), max %.4f (<= 2.0)\n", name, t_means.size(), t_mean, t_max);
            CHECK(t_mean <= 0.5);
            CHECK(t_max <= 2.0);
        }
    }

    rt->stop();
    CHECK(wait_for([&] { return rt->finished(); }, 60));
    rt.reset();
#ifdef _WIN32
    DestroyWindow(hwnd);
#endif
    pump();
    std::printf("thumb_route: %s\n", check_result() == 0 ? "PASS" : "FAIL");
    return check_result();
}
