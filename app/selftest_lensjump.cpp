// --selftest-lensjump <photos...> --data-dir <d> (plan 22d, investigation section 3): how far the first picture of a photo (the embedded
// JPEG, a Preview frame) stands from its film render (the Load frame, film None: the app's start settings) on the real window at Fit.
//
// Per photo, opened alone (a one-photo source, no catalog: no Standard Preview, the photo never held): picture A is the canvas of the View
// right after its Preview frame (raced: a Load frame came first; tried once more, then FAILED), picture B the canvas once its Load frame is
// shown and the window is idle. Both canvases' luminance; patches of 48 device px (a 16 x 10 grid inset 4 % of the image rectangle, and 8
// rays to the corners and side middles at 0.85, 0.9, 0.95 of the way there) with std >= 0.02 are found in B (+-96 px at 1/4 scale, then
// +-6 px, parabola sub-pixel; NCC >= 0.8, tests/test_lens_jpeg.cpp's match()); |d| as measured, no fitted scale or shift. Neighbour filter
// (plan 22d fix): a patch whose (dx, dy) is more than 1 px from the median (dx, dy) of its 8 nearest matched patches is an isolated false
// match and dropped (counted). The line gives 0x7036, the first picture's size, n (kept), dropped, median, p95, p99 and max |d| (device px
// and % of the image rectangle's half-diagonal H) and the fitted scale and shift, the largest jump's patch (at, ncc) and the open to its
// Preview and Load frames (ms) (diagnostic). Gate (a Sony): p95 <= 0.10 % H, p99 <= 0.20 % H; n < 40 kept is "too flat" (not judged, not
// failed); unfiltered=(median, p95, p99 % H) of every matched patch (diagnostic). Other makes, and every photo with --measure, are printed only.
// held (two photos or more, F3): the photos as one source; each of two steps to a neighbour the hold has decoded draws no Preview frame;
// first_ms: the step to its first frame (the Load).
#include <QKeyCombination>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/library.hpp"
#include "app/loader.hpp"
#include "app/main_window.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "display/canvas.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

struct Plane {
    int w = 0, h = 0;
    std::vector<float> v;
    float at(int x, int y) const { return v[size_t(y) * size_t(w) + size_t(x)]; }
};

Plane luma(const NavImage& n) {   // Rec. 709 weights on the canvas's (encoded) bytes, 0..1
    Plane p{n.width, n.height, std::vector<float>(size_t(n.width) * size_t(n.height))};
    for (size_t i = 0; i < p.v.size(); ++i) {
        const uint32_t c = n.bgra[i];
        p.v[i] = float((0.0722 * (c & 0xff) + 0.7152 * ((c >> 8) & 0xff) + 0.2126 * ((c >> 16) & 0xff)) / 255.0);
    }
    return p;
}

Plane quarter(const Plane& a) {
    Plane q{a.w / 4, a.h / 4, {}};
    q.v.resize(size_t(q.w) * size_t(q.h));
    for (int y = 0; y < q.h; ++y)
        for (int x = 0; x < q.w; ++x) {
            double s = 0;
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) s += a.at(4 * x + i, 4 * y + j);
            q.v[size_t(y) * size_t(q.w) + size_t(x)] = float(s / 16);
        }
    return q;
}

// tests/test_lens_jpeg.cpp's ncc, patch_std and match (copied)
double ncc(const Plane& a, int ax, int ay, const Plane& b, int bx, int by, int n) {
    if (bx < 0 || by < 0 || bx + n > b.w || by + n > b.h || ax < 0 || ay < 0 || ax + n > a.w || ay + n > a.h) return -2;
    double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    for (int y = 0; y < n; ++y) {
        const float* pa = &a.v[size_t(ay + y) * size_t(a.w) + size_t(ax)];
        const float* pb = &b.v[size_t(by + y) * size_t(b.w) + size_t(bx)];
        for (int x = 0; x < n; ++x) {
            const double u = pa[x], v = pb[x];
            sa += u, sb += v, saa += u * u, sbb += v * v, sab += u * v;
        }
    }
    const double m = double(n) * n, va = saa - sa * sa / m, vb = sbb - sb * sb / m;
    if (va <= 0 || vb <= 0) return -2;
    return (sab - sa * sb / m) / std::sqrt(va * vb);
}

double patch_std(const Plane& a, int ax, int ay, int n) {
    double s = 0, ss = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const double u = a.at(ax + x, ay + y);
            s += u, ss += u * u;
        }
    const double m = double(n) * n;
    return std::sqrt(std::max(0.0, ss / m - (s / m) * (s / m)));
}

struct Match {
    bool ok = false;
    double dx = 0, dy = 0, score = 0;
};

Match match(const Plane& a, const Plane& b, const Plane& qa, const Plane& qb, int cx, int cy, int n, int range) {
    int bx = 0, by = 0;
    {
        const int qn = n / 4, qx = cx / 4 - qn / 2, qy = cy / 4 - qn / 2, qr = range / 4;
        double best = -3;
        for (int dy = -qr; dy <= qr; ++dy)
            for (int dx = -qr; dx <= qr; ++dx) {
                const double s = ncc(qa, qx, qy, qb, qx + dx, qy + dy, qn);
                if (s > best) best = s, bx = 4 * dx, by = 4 * dy;
            }
        range = 6;
    }
    const int ax = cx - n / 2, ay = cy - n / 2;
    double best = -3;
    int fx = 0, fy = 0;
    for (int dy = by - range; dy <= by + range; ++dy)
        for (int dx = bx - range; dx <= bx + range; ++dx) {
            const double s = ncc(a, ax, ay, b, ax + dx, ay + dy, n);
            if (s > best) best = s, fx = dx, fy = dy;
        }
    Match m;
    if (best < -1) return m;
    const auto sub = [&](double l, double c, double r) {
        const double d = l - 2 * c + r;
        return d < 0 ? std::clamp(0.5 * (l - r) / d, -0.5, 0.5) : 0.0;
    };
    const double l = ncc(a, ax, ay, b, ax + fx - 1, ay + fy, n), r = ncc(a, ax, ay, b, ax + fx + 1, ay + fy, n);
    const double u = ncc(a, ax, ay, b, ax + fx, ay + fy - 1, n), d = ncc(a, ax, ay, b, ax + fx, ay + fy + 1, n);
    m.ok = l > -1 && r > -1 && u > -1 && d > -1;
    m.dx = fx + sub(l, best, r);
    m.dy = fy + sub(u, best, d);
    m.score = best;
    return m;
}

struct Jump {
    int n = 0, dropped = 0;   // n: the patches kept; dropped: by the neighbour filter
    double H = 0, median = -1, p95 = -1, p99 = -1, max = -1;
    double all_median = -1, all_p95 = -1, all_p99 = -1;   // before the neighbour filter (diagnostic)
    double scale = 0, sx = 0, sy = 0;   // b - c = scale (a - c) + (sx, sy), least squares (diagnostic)
    double wx = 0, wy = 0, wscore = 0;   // the largest jump's patch: its centre (fractions of the rectangle) and NCC (diagnostic)
};

// skip: the zoom text's box over the canvas's middle (device px; w 0: none)
Jump measure(const NavImage& na, const NavImage& nb, const display::CanvasRect& r, const display::CanvasRect& skip) {
    constexpr int kN = 48, kRange = 96;
    const Plane a = luma(na), b = luma(nb), qa = quarter(a), qb = quarter(b);
    const double cx = r.x + r.w / 2.0, cy = r.y + r.h / 2.0;
    std::vector<std::pair<double, double>> centres;
    for (int j = 0; j < 10; ++j)
        for (int i = 0; i < 16; ++i) centres.emplace_back(r.x + r.w * (0.04 + 0.92 * i / 15), r.y + r.h * (0.04 + 0.92 * j / 9));
    for (const auto& [ex, ey] : {std::pair{0.0, 0.0}, {1.0, 0.0}, {0.0, 1.0}, {1.0, 1.0}, {0.5, 0.0}, {0.5, 1.0}, {0.0, 0.5}, {1.0, 0.5}})
        for (const double t : {0.85, 0.9, 0.95}) {
            const double px = r.x + r.w * ex, py = r.y + r.h * ey;
            centres.emplace_back(cx + t * (px - cx), cy + t * (py - cy));
        }
    struct Found {
        int px, py;
        double dx, dy, score;
    };
    std::vector<Found> found;
    for (const auto& [fx, fy] : centres) {
        const int px = int(std::lround(fx)), py = int(std::lround(fy));
        const int x0 = px - kN / 2, y0 = py - kN / 2;
        if (x0 < r.x || y0 < r.y || x0 + kN > r.x + r.w || y0 + kN > r.y + r.h) continue;   // the patch inside the image rectangle
        if (skip.w > 0 && x0 < skip.x + skip.w && x0 + kN > skip.x && y0 < skip.y + skip.h && y0 + kN > skip.y) continue;
        if (patch_std(a, x0, y0, kN) < 0.02) continue;
        const Match m = match(a, b, qa, qb, px, py, kN, kRange);
        if (!m.ok || m.score < 0.8) continue;
        found.push_back({px, py, m.dx, m.dy, m.score});
    }
    // plan 22d fix: an isolated false match out; a patch whose (dx, dy) stands more than 1 px from the median (dx, dy) (each part's median)
    // of its 8 nearest matched patches is dropped (fewer than 9 matched: none)
    std::vector<double> d;
    std::vector<std::array<double, 4>> uv;   // a - c, b - c
    std::array<double, 3> worst{};
    int dropped = 0;
    for (const Found& f : found) {
        if (found.size() >= 9) {
            std::vector<std::pair<double, const Found*>> near_by;
            for (const Found& o : found)
                if (&o != &f) near_by.emplace_back(std::hypot(o.px - f.px, o.py - f.py), &o);
            std::partial_sort(near_by.begin(), near_by.begin() + 8, near_by.end(),
                              [](const auto& p, const auto& q) { return p.first < q.first; });
            std::vector<double> nx, ny;
            for (int k = 0; k < 8; ++k) nx.push_back(near_by[size_t(k)].second->dx), ny.push_back(near_by[size_t(k)].second->dy);
            if (std::hypot(f.dx - median_of(nx), f.dy - median_of(ny)) > 1.0) {
                ++dropped;
                continue;
            }
        }
        if (d.empty() || std::hypot(f.dx, f.dy) > *std::max_element(d.begin(), d.end()))
            worst = {(f.px - r.x) / double(r.w), (f.py - r.y) / double(r.h), f.score};
        d.push_back(std::hypot(f.dx, f.dy));
        uv.push_back({f.px - cx, f.py - cy, f.px + f.dx - cx, f.py + f.dy - cy});
    }
    Jump j;
    j.dropped = dropped;
    std::vector<double> all;
    for (const Found& f : found) all.push_back(std::hypot(f.dx, f.dy));
    j.all_median = median_of(all), j.all_p95 = percentile(all, 0.95), j.all_p99 = percentile(all, 0.99);
    j.n = int(d.size());
    j.H = std::hypot(r.w, r.h) / 2;
    if (d.empty()) return j;
    j.median = median_of(d);
    j.p95 = percentile(d, 0.95);
    j.p99 = percentile(d, 0.99);
    j.max = *std::max_element(d.begin(), d.end());
    j.wx = worst[0], j.wy = worst[1], j.wscore = worst[2];
    double mu[4] = {0, 0, 0, 0};
    for (const auto& e : uv)
        for (int k = 0; k < 4; ++k) mu[k] += e[size_t(k)] / double(uv.size());
    double num = 0, den = 0;
    for (const auto& e : uv) {
        num += (e[0] - mu[0]) * (e[2] - mu[2]) + (e[1] - mu[1]) * (e[3] - mu[3]);
        den += (e[0] - mu[0]) * (e[0] - mu[0]) + (e[1] - mu[1]) * (e[1] - mu[1]);
    }
    j.scale = den > 0 ? num / den : 0;
    j.sx = mu[2] - j.scale * mu[0];
    j.sy = mu[3] - j.scale * mu[1];
    return j;
}

std::string upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

int selftest_lensjump(const Options& o) {
    const auto say = [&](const std::string& text) { print_line("selftest-lensjump: " + text, o.report); };
    if (o.data_dir.empty() || o.photos.empty()) {
        say("usage error: --selftest-lensjump <photos...> --data-dir <d>");
        return 1;
    }
    const fs::path d = normal_path(o.data_dir);
    const fs::path app_json = d.parent_path() / (d.stem().wstring() + L"-app.json");
    std::error_code ec;
    fs::remove(app_json, ec);
    const auto stamp_before = config_stamp();
    std::vector<FrameTimes> seen;
    size_t errors = 0;
    auto w = std::make_unique<MainWindow>(/*activate=*/false);
    w->config_path = app_json;
    w->on_load_error = [&](const std::wstring&) { ++errors; };
    w->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    if (!w->start_rendering(o.validate)) {
        say("FAILED: no rendering: " + narrow(w->status()));
        return 1;
    }
    auto guard = std::make_unique<RealMouseGuard>(w.get());
    w->show();
    cover_work_area(*w);
    const bool ready = pump_until([&] { return w->renderer()->ready(); }, Clock::now() + std::chrono::seconds(60));
    bool all = ready;
    const auto first = [&](uint64_t g, size_t from = 0) -> std::optional<FrameTimes> {   // its first Preview or Load frame
        for (size_t i = from; i < seen.size(); ++i)
            if (seen[i].generation == g && (seen[i].kind == JobKind::Preview || seen[i].kind == JobKind::Load)) return seen[i];
        return std::nullopt;
    };
    const auto has = [&](uint64_t g, JobKind k, size_t from, size_t to) {
        for (size_t i = from; i < std::min(to, seen.size()); ++i)
            if (seen[i].generation == g && seen[i].kind == k) return true;
        return false;
    };
    const auto wait_load = [&](uint64_t g) {
        return pump_until([&] { return has(g, JobKind::Load, 0, seen.size()); }, Clock::now() + std::chrono::seconds(120));
    };
    const auto wait_idle = [&] {   // no new frame for 700 ms
        const auto stop = Clock::now() + std::chrono::seconds(60);
        for (;;) {
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n || Clock::now() > stop) return;
        }
    };
    struct Shot {
        std::optional<NavImage> pic;
        size_t at = 0;        // seen.size() when it came: the frames up to its View
        bool zoom = false;    // the zoom text was over the canvas
    };
    const auto capture = [&] {
        Shot s;
        w->capture_canvas([&](const NavImage& v) {
            s.pic = v;
            s.at = seen.size();
            s.zoom = !w->zoom_text().empty();
        });
        pump_until([&] { return s.pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
        return s;
    };

    for (size_t k = 0; ready && k < o.photos.size(); ++k) {
        const fs::path& p = o.photos[k];
        std::string set = "none", make;
        try {
            const raw::LensFileInfo l = raw::read_lens(p);
            if (l.tags.sony_dist_set) set = std::to_string(*l.tags.sony_dist_set);
            make = raw::read_info(p).make;
        } catch (const std::exception& e) {
            say(u8(p.filename()) + " FAILED: " + e.what());
            all = false;
            continue;
        }
        Shot a;
        std::optional<FrameTimes> pv;
        uint64_t g = 0;
        bool raced = true;
        Clock::time_point t_open{};
        size_t s_open = 0;
        for (int attempt = 0; attempt < 2 && raced; ++attempt) {
            if (attempt) {   // another photo between: this one is not held when it comes back
                if (o.photos.size() < 2) break;
                w->open_photo(o.photos[(k + 1) % o.photos.size()]);
                wait_load(w->generation());
                wait_idle();
            }
            const size_t s0 = seen.size();
            s_open = s0, t_open = Clock::now();
            w->open_photo(p);
            g = w->generation();
            pump_until([&] { return first(g, s0).has_value(); }, Clock::now() + std::chrono::seconds(60));
            pv = first(g, s0);
            if (!pv || pv->kind != JobKind::Preview) continue;
            a = capture();
            raced = !a.pic || has(g, JobKind::Load, s0, a.at);
        }
        wait_load(g);
        wait_idle();
        wait_zoom_text_gone(*w);
        const Shot b = capture();
        const QSize img = w->photo_size();
        const std::string name = u8(p.filename());
        // the open (its last try) to its Preview and Load frames presented (-1: none)
        const auto ms_to = [&](JobKind kind) {
            for (size_t i = s_open; i < seen.size(); ++i)
                if (seen[i].generation == g && seen[i].kind == kind) return ms_of(seen[i].presented - t_open);
            return -1.0;
        };
        const std::string times = std::format("preview_ms={:.1f} load_ms={:.1f}", ms_to(JobKind::Preview), ms_to(JobKind::Load));
        if (raced || !b.pic || b.pic->width != a.pic->width || b.pic->height != a.pic->height || img.width() <= 0) {
            say(std::format("lens_jump {} FAILED: raced={} preview={} b={} {}", name, raced, pv.has_value(), b.pic.has_value(), times));
            all = false;
            continue;
        }
        const int cw = a.pic->width, ch = a.pic->height;
        const int inset = int(std::lround(theme::kCanvasInset * w->canvas()->devicePixelRatioF()));
        const display::CanvasRect r =
            display::image_rect(display::fit_view(img.width(), img.height(), cw, ch, inset), img.width(), img.height(), cw, ch);
        display::CanvasRect skip;
        if (a.zoom) skip = {cw / 2 - 250, ch / 2 - 70, 500, 140};
        const Jump j = measure(*a.pic, *b.pic, r, skip);
        const auto pc = [&](double px) { return px < 0 ? -1.0 : 100.0 * px / j.H; };
        const bool gated = !o.measure && upper(make).rfind("SONY", 0) == 0;
        const bool flat = j.n < 40;   // plan 22d fix: too few patches after the filter to judge: "too flat", not a failure
        const bool ok = flat || (pc(j.p95) <= 0.10 && pc(j.p99) <= 0.20);
        say(std::format("lens_jump {} make={} 0x7036={} first={}x{} frame={}x{} rect={}x{} H={:.1f} n={} dropped={} median={:.2f}px({:.3f}%) "
                        "p95={:.2f}px({:.3f}%) p99={:.2f}px({:.3f}%) max={:.2f}px({:.3f}%) at=({:.2f},{:.2f}) ncc={:.3f} fit_scale={:.6f} "
                        "shift=({:.2f},{:.2f}) unfiltered=({:.3f}%,{:.3f}%,{:.3f}%) zoom_skip={} {} {}",
                        name, make, set, pv->width, pv->height, img.width(), img.height(), r.w, r.h, j.H, j.n, j.dropped, j.median,
                        pc(j.median), j.p95, pc(j.p95), j.p99, pc(j.p99), j.max, pc(j.max), j.wx, j.wy, j.wscore, j.scale, j.sx, j.sy,
                        pc(j.all_median), pc(j.all_p95), pc(j.all_p99), a.zoom, times, gated ? (flat ? "too flat" : ok ? "ok" : "FAILED") : "printed"));
        if (gated) all = all && ok;
    }

    // held (F3): steps to a neighbour the hold has decoded
    if (ready && o.photos.size() >= 2) {
        w->open_files(o.photos);
        wait_load(w->generation());
        std::string why, ms;
        for (int step = 0; step < 2 && w->current() + 1 < w->source().photos.size(); ++step) {
            const fs::path next = w->source().photos[w->current() + 1].path;
            const bool held = pump_until(
                [&] {
                    const auto h = w->loader()->held();
                    return std::find(h.begin(), h.end(), next) != h.end();
                },
                Clock::now() + std::chrono::seconds(60));
            settle(200);
            const size_t s0 = seen.size();
            const auto t = Clock::now();
            w->show_index(w->current() + 1);
            const uint64_t g = w->generation();
            wait_load(g);
            const bool preview = has(g, JobKind::Preview, s0, seen.size());
            const std::optional<FrameTimes> f = first(g, s0);
            ms += std::format("{}{:.1f}", ms.empty() ? "" : "/", f ? ms_of(f->presented - t) : -1.0);
            if (!held || preview) why += std::format("{}step{}:held={},preview={}", why.empty() ? "" : ",", step + 1, held, preview);
            wait_idle();
        }
        say(std::format("held first_ms={} {}", ms, why.empty() ? "ok" : "FAILED(" + why + ")"));
        all = all && why.empty();
    }

    guard.reset();
    w->on_frame = {};
    w->close();
    pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(30));
    w.reset();
    fs::remove(app_json, ec);
    const bool untouched = config_stamp() == stamp_before;
    if (!untouched) say("FAILED: the user's config or catalog changed");
    all = all && untouched && errors == 0;
    say(std::format("{} (load errors {})", all ? "passed" : "FAILED", errors));
    return all ? 0 : 1;
}

}  // namespace otaru::app
