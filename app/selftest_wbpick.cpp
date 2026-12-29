#include <QAction>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/point_color_panel.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/reduce.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhotoA = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kPhotoB = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
}  // namespace

// plan 16 task 6 (P16-R10, R11): the White Balance Selector on the real window with Qt events, in a catalog of two CC0 photos:
//  wbpick_mode (W, the button and the menu are one state; the cross cursor; Esc and a photo change end it with no step; Library's W goes to Develop;
//  crop mode and the eyedropper never both), wbpick_click (one click: one "wb_pick" step, the mode over, the settings the Task 5 functions' own at the
//  same screen point, the patch grey after the new matrix, Ctrl+Z and Ctrl+Y bit for bit, the same click again makes no step), wbpick_geometry (a turned,
//  mirrored, cropped photo, strict at angle 0 and loose at 5 degrees: the point on screen is the one measured), wbpick_edges (off the photo, a patch too dark, Point Color's chip and
//  the eyedropper one at a time, `\` pressed), config (the user's files untouched). --pictures <dir>: the window pictures instead (no checks).
// Exit 0 when every check passes, else 1.
int selftest_wbpick(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-wbpick: usage error: --selftest-wbpick <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-wbpick: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-wbpick: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(600);
    std::string line = "selftest-wbpick:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    struct Why {
        std::string s;
        void operator()(const char* part, bool ok) {
            if (!ok) s += std::string(s.empty() ? "" : ",") + part;
        }
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->close();
        const bool ok = w->closed() && !w->catalog();
        guard.reset();
        w.reset();
        return ok;
    };
    const auto first_frame = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
    };
    const auto key = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto esc = [&] {   // the key press itself: send_key would trigger the actions whose shortcut it is
        QKeyEvent e(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(w->canvas(), &e);
        settle(60);
    };
    const auto open_at = [&](size_t i) {
        click_cell_of(w->filmstrip(), i);
        return loaded();
    };
    const auto wait_idle = [&] {   // the render of what was asked for is on screen
        const auto stop = Clock::now() + std::chrono::seconds(60);
        for (;;) {   // no new frame for 700 ms
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n) return true;
            if (Clock::now() > stop) return false;
        }
    };
    const auto steps = [&] { return w->history().position(); };   // the steps done (an undone one is in the redo tail)
    const auto control = [&](size_t i) { return std::string(w->history().step(i).control); };
    const auto canvas_dpr = [&] { return w->canvas()->devicePixelRatioF(); };
    const auto inset = [&] { return int(std::lround(theme::kCanvasInset * canvas_dpr())); };
    // frame px (the picture on screen, shown_size) -> the canvas's logical px
    const auto at = [&](double fx, double fy) {
        const QSize s = w->canvas()->device_size();
        const QSize f = w->shown_size();
        const double dpr = canvas_dpr();
        const display::CanvasView c = display::fit_view(f.width(), f.height(), s.width(), s.height(), inset());
        return QPointF((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr);
    };
    double last_click_ms = 0;   // plan 16 task 7 measure: the press and the let-go sent (the pick runs inside, on the UI thread)
    const auto click = [&](QPointF p) {   // a left press and its let-go on the canvas
        const Clock::time_point t0 = Clock::now();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent* e = mouse(w->canvas(), t, p);
            QCoreApplication::sendEvent(w->canvas(), e);
            delete e;
        }
        last_click_ms = ms_of(Clock::now() - t0);
        settle(150);
    };
    const auto picking = [&] { return w->canvas()->picking(); };
    const auto dropper = [&] { return w->adjustments().wb_dropper(); };
    const auto tool = [&] { return w->action(Act::WbSelector); };
    // the pick's own route, written again here: the screen point -> the pixel of the picture shown -> the upright photo's point -> the patch's mean
    struct Solve {
        std::optional<Vec3> mean;
        std::optional<CctDuv> target;
        std::optional<PickPixel> px;   // the pixel of the picture shown the point lands on
    };
    const auto solve_at = [&](QPointF lp) {
        Solve r;
        const raw::LinearImage& in = w->decode()->image;
        const Geometry& g = w->settings().geometry;
        const QSize cs = w->canvas()->device_size(), f = w->shown_size();
        const PxSize out = geometry_size(w->photo_size().width(), w->photo_size().height(), g);
        const double dpr = canvas_dpr();
        const std::optional<PickPixel> px = pick_pixel(w->view(), std::floor(lp.x() * dpr), std::floor(lp.y() * dpr), f.width(), f.height(), cs.width(),
                                                       cs.height(), inset(), out.w, out.h);
        if (!px) return r;
        r.px = px;
        Vec2 p = upright_point(w->photo_size().width(), w->photo_size().height(), g, Transform{}, px->x, px->y);
        p = {p[0] * in.width / w->photo_size().width(), p[1] * in.height / w->photo_size().height()};
        r.mean = patch_mean_of(in, p, pick_radius(std::max(in.width, in.height)));
        if (w->adjustments().photo()) r.target = neutral_target(w->renderer()->baked(), *w->adjustments().photo(), *r.mean);
        return r;
    };
    const auto residual = [&](const RenderSettings& s, Vec3 mean) {   // max(|log R/G|, |log B/G|) of the patch after the settings' matrix
        const Vec2 xy = *w->adjustments().photo();
        const Vec3 c = wb_matrix(w->renderer()->baked(), xy, cct_duv_to_xy(s.wb_temperature_k, s.wb_tint / kTintScale)) * mean;
        return std::max(std::abs(std::log(c[0] / c[1])), std::abs(std::log(c[2] / c[1])));
    };
    // The flattest, least coloured, bright place of an image of w x h (a 17 x 17 grid over its middle): flat: the patch of radius r against the one of 3r
    const auto smoothest = [&](const std::vector<float>& rgb, int iw, int ih, int r) {
        Vec2 best{iw / 2.0, ih / 2.0};
        double score = 1e9;
        for (int j = 0; j < 17; ++j)
            for (int i = 0; i < 17; ++i) {
                const Vec2 p{std::floor(iw * (0.1 + 0.8 * i / 16)) + 0.5, std::floor(ih * (0.1 + 0.8 * j / 16)) + 0.5};
                const Vec3 m = patch_mean(rgb, iw, ih, p, r), m3 = patch_mean(rgb, iw, ih, p, 3 * r);
                if (m[1] < 0.02 || m[1] > 0.6) continue;
                const double d = std::max({std::abs(m[0] - m3[0]), std::abs(m[1] - m3[1]), std::abs(m[2] - m3[2])}) / m[1];
                // flat first, then the least coloured: the light that greys a strong colour is far out, where the solve moves a lot for a little change in the patch
                const double chroma = std::abs(m[0] / m[1] - 1) + std::abs(m[2] / m[1] - 1), s = (d < 0.02 ? 0 : d) + chroma;
                if (s < score) score = s, best = p;
            }
        return best;
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-wbpick: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa, pb});
    loaded();
    if (w->source().photos.size() != 2) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    open_at(0);
    wait_idle();
    Panel& panel = w->adjustments();

    // --pictures <dir>: the window pictures (plan 16 task 6, step 3), no checks: the section with the button off, then on (the mode waiting for its click)
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-12-03_window_wbpick-" + widen(std::string(what) + "-" + tag) + L"_plan16-task6.png")).wstring());
        };
        const double dpr = w->devicePixelRatioF();
        const auto picture = [&](const char* what) {
            wait_idle();
            wait_zoom_text_gone(*w);
            std::optional<NavImage> frame;
            w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
            const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return got && window_image(*w, dpr, &*frame).save(name(what));
        };
        bool ok = picture("off");
        key(Qt::Key_W);
        ok = picture("on") && ok;
        print_line(std::string("selftest-wbpick: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // The most textured place of an image (a 17 x 17 grid over its middle) that is not strongly coloured and not dark: the patch of radius r against the one of 3r
    const auto textured = [&](const std::vector<float>& rgb, int iw, int ih, int r) {
        Vec2 best{iw / 2.0, ih / 2.0};
        double score = -1;
        for (int j = 0; j < 17; ++j)
            for (int i = 0; i < 17; ++i) {
                const Vec2 p{std::floor(iw * (0.1 + 0.8 * i / 16)) + 0.5, std::floor(ih * (0.1 + 0.8 * j / 16)) + 0.5};
                const Vec3 m = patch_mean(rgb, iw, ih, p, r), m3 = patch_mean(rgb, iw, ih, p, 3 * r);
                if (m[1] < 0.02 || m[1] > 0.6 || std::abs(m[0] / m[1] - 1) + std::abs(m[2] / m[1] - 1) > 0.5) continue;
                const double d = std::max({std::abs(m[0] - m3[0]), std::abs(m[1] - m3[1]), std::abs(m[2] - m3[2])}) / m[1];
                if (d > score) score = d, best = p;
            }
        return best;
    };

    // ---- wbpick_mode
    {
        Why why;
        const size_t s0 = steps();
        why("button", dropper() != nullptr && dropper()->isEnabled() && !dropper()->on());
        why("start_off", !picking() && !tool()->isChecked());
        key(Qt::Key_W);
        why("w_on", picking() && tool()->isChecked() && dropper()->on());
        why("cross", w->canvas()->cursor().shape() == Qt::CrossCursor);
        key(Qt::Key_W);
        why("w_off", !picking() && !tool()->isChecked() && !dropper()->on());
        dropper()->click();
        settle(40);
        why("button_on", picking() && tool()->isChecked() && dropper()->on());
        dropper()->click();
        settle(40);
        why("button_off", !picking() && !tool()->isChecked() && !dropper()->on());
        tool()->trigger();
        settle(40);
        why("menu_on", picking() && tool()->isChecked() && dropper()->on());
        esc();
        why("esc", !picking() && !tool()->isChecked() && !dropper()->on() && steps() == s0);
        QMenu* photo = menu_titled(*w, qtr(Str::MenuPhoto));
        why("in_menu", photo && action_texted(photo, qtr(Str::WbSelector)) == tool());
        w->set_mode(Mode::Grid);
        key(Qt::Key_W);
        why("library_w", w->mode() == Mode::Develop && picking() && tool()->isChecked());
        key(Qt::Key_R);   // crop mode takes over: the eyedropper ends, and is off while the mode is on
        why("r_ends", w->crop_mode() && !picking() && !tool()->isChecked() && !dropper()->on());
        why("crop_greys", !tool()->isEnabled() && !dropper()->isEnabled());   // the button and the action look off while the mode is on
        key(Qt::Key_W);
        why("crop_refuses", !picking() && !tool()->isChecked());
        dropper()->click();
        settle(40);
        why("crop_button_refused", !picking() && !dropper()->on());
        key(Qt::Key_R);
        why("crop_off", !w->crop_mode() && tool()->isEnabled() && dropper()->isEnabled());
        key(Qt::Key_W);
        why("on_again", picking());
        open_at(1);
        wait_idle();
        why("photo_ends", !picking() && !tool()->isChecked() && !dropper()->on());
        why("no_step", steps() == 0);
        open_at(0);
        wait_idle();
        // the Angle slider's drag turns crop mode on until its let-go: both are off while it is held
        if (SliderRow* angle = panel.slider("crop_angle")) {
            angle->on_value(4.0, true, false);
            settle(60);
            why("drag_greys", w->crop_mode() && !tool()->isEnabled() && !dropper()->isEnabled());
            angle->on_value(4.0, false, false);
            settle(100);
            why("drag_back", !w->crop_mode() && tool()->isEnabled() && dropper()->isEnabled());
            key(Qt::CTRL | Qt::Key_Z);
            why("drag_undone", w->history().position() == 0);
        } else {
            why("angle_row", false);
        }
        check("wbpick_mode", why.s.empty(), why.s);
    }

    // ---- wbpick_click
    RenderSettings before;
    {
        Why why;
        const raw::LinearImage& in = w->decode()->image;
        const Vec2 f = smoothest(raw::aces_floats(in), in.width, in.height, pick_radius(std::max(in.width, in.height)));
        const QSize shown = w->shown_size();
        const QPointF lp = at(f[0] * shown.width() / in.width, f[1] * shown.height() / in.height);
        const Solve sv = solve_at(lp);
        why("solves", sv.px && sv.target.has_value());
        before = w->settings();
        const size_t s0 = steps();
        key(Qt::Key_W);
        click(lp);
        print_line(std::format("selftest-wbpick: measure wb_pick_click_ms={:.1f} photo={}x{}", last_click_ms, in.width, in.height), o.report);
        why("one_step", steps() == s0 + 1 && control(s0) == "wb_pick");
        why("label", step_label("wb_pick", w->settings(), *panel.photo(), panel.profiles()) == std::wstring(tr(Str::WbSelector)));
        why("mode_over", !picking() && !tool()->isChecked() && !dropper()->on());
        const RenderSettings after = w->settings();
        if (sv.target) {
            RenderSettings want = before;
            const bool clamped = apply_wb_pick(want, *sv.target);
            why("settings", after == want);
            why("custom", after.wb_custom);
            if (!clamped) why("grey", residual(after, *sv.mean) <= 1e-3);
            else why("clamp_note", w->status() == std::wstring(tr(Str::WbPickClamped)));
        }
        why("panel_shows", panel.settings() == after);
        key(Qt::CTRL | Qt::Key_Z);
        why("undo", w->settings() == before && steps() == s0 && w->history().steps() == s0 + 1);
        key(Qt::CTRL | Qt::Key_Y);
        why("redo", w->settings() == after);
        key(Qt::Key_W);
        click(lp);
        why("again_no_step", steps() == s0 + 1 && w->settings() == after && !picking());
        key(Qt::CTRL | Qt::Key_Z);
        why("undo_back", w->settings() == before);
        check("wbpick_click", why.s.empty(), why.s);
    }

    // ---- wbpick_geometry. Two cases, each a turned, mirrored, cropped photo; the point on screen is measured through apply_geometry's own output.
    //  strict (angle 0): apply_geometry is an exact copy, so the pick's patch is the very pixels of the output's patch (only summed in another order): K
    //  and tint agree to 1e-6, on a TEXTURED patch, where a pixel's shift in the mapping (a wrong +0.5, floor or turn) moves the result a lot.
    //  loose (5 degrees): a sanity check only. The output's patch is bilinear and turned by 5 degrees, the pick's is the axis-aligned one in the upright photo,
    //  so even on the flattest patch they differ (K 8.5e-4, tint 0.39 seen): K 1e-3 and tint 0.5 (0.25 % of the slider) are the tolerances.
    const auto geometry_case = [&](const char* name, double angle, bool strict) {
        Why why;
        RenderSettings g = w->settings();
        g.geometry = {};
        g.geometry.turn = 1, g.geometry.mirror = true, g.geometry.w = 0.6, g.geometry.h = 0.5, g.geometry.angle = angle;
        g.geometry = clamped_geometry(g.geometry);
        panel.set_settings(g);
        w->settings_changed(g, Change{"crop", false, false});
        wait_idle();
        const raw::LinearImage& in = w->decode()->image;
        const PxSize out = geometry_size(w->photo_size().width(), w->photo_size().height(), w->settings().geometry);
        why("cropped", out.w < w->photo_size().width() && w->shown_size() == QSize(out.w, out.h));
        const std::vector<float> img = apply_geometry<float>(raw::aces_floats(in), in.width, in.height, 3, w->settings().geometry);
        const int r = pick_radius(std::max(in.width, in.height));
        const Vec2 f = strict ? textured(img, out.w, out.h, r) : smoothest(img, out.w, out.h, r);
        const QPointF lp = at(std::floor(f[0]) + 0.5, std::floor(f[1]) + 0.5);
        const std::optional<Vec2> xy = panel.photo();
        const std::optional<PickPixel> hit = solve_at(lp).px;   // the click's own pixel: a device pixel is several photo pixels wide
        why("hit", hit.has_value());
        const Vec3 mean = hit ? patch_mean(img, out.w, out.h, {hit->x + 0.5, hit->y + 0.5}, r) : Vec3{};
        const std::optional<CctDuv> want = xy && hit ? neutral_target(w->renderer()->baked(), *xy, mean) : std::nullopt;
        why("want", want.has_value());
        const RenderSettings start_settings = w->settings();
        const size_t s0 = steps();
        key(Qt::Key_W);
        click(lp);
        why("step", steps() == s0 + 1 && control(s0) == "wb_pick");
        if (want) {
            const RenderSettings got = w->settings();
            const double want_tint = want->duv * kTintScale;
            const double dk = std::abs(got.wb_temperature_k - want->cct) / want->cct, dt = std::abs(got.wb_tint - want_tint);
            line += std::string(" ") + name + "[K_rel=" + std::to_string(dk) + " tint_diff=" + std::to_string(dt) + "]";
            const bool ok = strict ? dk <= 1e-6 && dt <= 1e-6 * std::max(1.0, std::abs(want_tint)) : dk <= 1e-3 && dt <= 0.5;
            why(("k:" + std::to_string(dk) + " tint:" + std::to_string(dt)).c_str(), ok);
        }
        key(Qt::CTRL | Qt::Key_Z);
        why("undo", w->settings() == start_settings);
        key(Qt::CTRL | Qt::Key_Z);   // the geometry's step
        check(name, why.s.empty(), why.s);
    };
    geometry_case("wbpick_geometry_strict", 0, true);
    geometry_case("wbpick_geometry_loose", 5, false);

    // ---- wbpick_edges
    {
        Why why;
        why("identity", w->settings().geometry.identity() && w->history().position() == 0);
        const size_t s0 = steps();
        key(Qt::Key_W);
        click(QPointF(3, 3));   // the letterbox
        why("outside", steps() == s0 && !picking() && w->status() == std::wstring(tr(Str::WbPickOutside)));
        // a patch under the threshold: a screen point whose own patch the solve refuses, found by the same route as the pick (photo A, else B); skipped when
        // neither photo has one
        const auto find_dark = [&]() -> std::optional<QPointF> {
            const QSize shown = w->shown_size();
            for (int j = 0; j < 80; ++j)
                for (int i = 0; i < 80; ++i) {
                    const QPointF lp = at(shown.width() * (i + 0.5) / 80, shown.height() * (j + 0.5) / 80);
                    const Solve sv = solve_at(lp);
                    if (sv.px && !sv.target) return lp;
                }
            return std::nullopt;
        };
        bool in_b = false;
        std::optional<QPointF> dark = find_dark();
        if (!dark) {
            open_at(1);
            wait_idle();
            in_b = true;
            dark = find_dark();
        }
        if (dark) {
            const size_t d0 = steps();
            key(Qt::Key_W);
            click(*dark);
            why("dark", steps() == d0 && !picking() && w->status() == std::wstring(tr(Str::WbPickDark)));
        } else {
            line += " wbpick_dark=skipped(no patch under the threshold)";
        }
        if (in_b) {
            open_at(0);
            wait_idle();
        }
        const raw::LinearImage& in = w->decode()->image;
        const int r = pick_radius(std::max(in.width, in.height));
        // Point Color's chip and the eyedropper: one at a time
        Chip* add = panel.point_color()->add_button();
        key(Qt::Key_W);
        add->click();
        settle(40);
        why("pc_over_wb", panel.point_color()->picking() && !dropper()->on() && !tool()->isChecked() && picking());
        key(Qt::Key_W);
        why("wb_over_pc", !panel.point_color()->picking() && dropper()->on() && tool()->isChecked() && picking());
        esc();
        why("esc_all", !picking() && !dropper()->on() && !panel.point_color()->picking());
        // `\`: the picture shown is the photo without film; the result is what the click makes without it
        RenderSettings filmed = w->settings();
        filmed.film = "kodak_portra_400";
        panel.set_settings(filmed);
        w->settings_changed(filmed, Change{"film", false, false});
        wait_idle();
        const Vec2 f = smoothest(raw::aces_floats(in), in.width, in.height, r);
        const QSize shown = w->shown_size();
        const QPointF lp = at(f[0] * shown.width() / in.width, f[1] * shown.height() / in.height);
        key(Qt::Key_W);
        click(lp);
        const RenderSettings plain = w->settings();
        key(Qt::CTRL | Qt::Key_Z);
        w->before_film(true);
        settle(300);
        const bool bypass = w->view().bypass;
        key(Qt::Key_W);
        click(lp);
        w->before_film(false);
        settle(100);
        why("bypass_on", bypass);
        why("bypass_same", w->settings() == plain);
        check("wbpick_edges", why.s.empty(), why.s);
    }

    // plan 16 task 7 measure (no check): the same one click on the 33 MP Sony, the pick's UI-thread time, three clicks (each undone)
    {
        size_t si = 0;
        for (size_t i = 0; i < w->source().photos.size(); ++i)
            if (w->source().photos[i].path.filename() == fs::path(kPhotoA)) si = i;
        open_at(si);
        wait_idle();
        const raw::LinearImage& in = w->decode()->image;
        const Vec2 f = smoothest(raw::aces_floats(in), in.width, in.height, pick_radius(std::max(in.width, in.height)));
        const QSize shown = w->shown_size();
        const QPointF lp = at(f[0] * shown.width() / in.width, f[1] * shown.height() / in.height);
        std::string ms;
        for (int k = 0; k < 3; ++k) {
            key(Qt::Key_W);
            click(lp);
            ms += std::format(" {:.1f}", last_click_ms);
            key(Qt::CTRL | Qt::Key_Z);
        }
        print_line(std::format("selftest-wbpick: measure wb_pick_click_sony_ms={} photo={}x{}", ms, in.width, in.height), o.report);
    }

    const bool cc0_same = listing(cc0) == cc0_before;
    check("config", config_stamp() == stamp_before && cc0_same && errors == 0);
    close();
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
