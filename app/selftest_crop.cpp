#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <numbers>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/crop_panel.hpp"
#include "app/crop_tool.hpp"
#include "app/edits.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
}  // namespace

// plan 15c task 5 (P15c-R5..R11, Review Focus 3): crop mode and the Crop & Rotate section on the real window with Qt events, in a catalog of two CC0 photos:
//  crop_enter_exit, crop_gestures, crop_keys, crop_undo_mix, crop_panel, crop_copy_paste, crop_reset (T2-I1), crop_bypass (T3-R1), crop_embedded (T4-I1),
//  crop_shift (plan 34: Shift keeps the photo's ratio), crop_close (a drag held at the close is one step), config (the user's files untouched).
//  --pictures <dir>: the window pictures instead (no checks).
// Exit 0 when every check passes, else 1.
int selftest_crop(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-crop: usage error: --selftest-crop <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB;
    for (const fs::path& f : {pa, pb})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-crop: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-crop: data-dir refused: " + why, o.report);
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
    std::string line = "selftest-crop:";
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
        const AppConfig cfg = load_app_config(app_json);
        n->set_crop_view(cfg.crop_aspect, cfg.crop_lock, cfg.crop_custom_w, cfg.crop_custom_h);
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
    const auto steps = [&] { return w->history().steps(); };
    const auto pos = [&] { return w->history().position(); };
    const auto control = [&](size_t i) { return std::string(w->history().step(i).control); };
    const auto geo = [&] { return w->settings().geometry; };
    const auto canvas_dpr = [&] { return w->canvas()->devicePixelRatioF(); };
    // frame px -> the canvas's logical px (the fitted view; the box's marks and the pictures are in frame px)
    const auto at = [&](double fx, double fy) {
        const QSize s = w->canvas()->device_size();
        const QSize f = w->shown_size();
        const double dpr = canvas_dpr();
        const display::CanvasView c = display::fit_view(f.width(), f.height(), s.width(), s.height(), int(std::lround(theme::kCanvasInset * dpr)));
        return QPointF((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr);
    };
    const auto send_mouse = [&](QEvent::Type t, QPointF p) {
        QMouseEvent* e = t == QEvent::MouseMove ? hover(w->canvas(), p) : mouse(w->canvas(), t, p);
        QCoreApplication::sendEvent(w->canvas(), e);
        delete e;
    };
    const auto drag = [&](QPointF from, QPointF to, bool release) {   // a held drag in a few moves
        send_mouse(QEvent::MouseButtonPress, from);
        for (int i = 1; i <= 6; ++i) {
            const QPointF p = from + (to - from) * (i / 6.0);
            QMouseEvent* e = mouse(w->canvas(), QEvent::MouseMove, p);
            QCoreApplication::sendEvent(w->canvas(), e);
            delete e;
        }
        if (release) send_mouse(QEvent::MouseButtonRelease, to);
    };
    const auto rendering_frames_since = [&](size_t from) {   // Drag or Release frames: a render
        return std::count_if(seen.begin() + long(from), seen.end(), [](const FrameTimes& f) { return f.kind == JobKind::Drag || f.kind == JobKind::Release; });
    };
    const auto turned = [&] {
        const PxSize t = turned_size(w->photo_size().width(), w->photo_size().height(), geo());
        return QSize(t.w, t.h);
    };
    const auto ref_of = [&](const fs::path& p) {
        for (const PhotoRef& r : w->catalog()->photos())
            if (r.path == normal_path(p)) return r;
        return PhotoRef{};
    };
    const auto idle_ok = [&] { return wait_idle(); };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-crop: " + up, o.report);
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
    const PhotoRef PA = w->source().photos[0], PB = w->source().photos[1];
    open_at(0);
    idle_ok();
    Panel& panel = w->adjustments();
    CropPanel* cp = panel.crop();
    QAction* tool = w->action(Act::CropTool);

    // --pictures <dir>: the window pictures (plan 15c task 5, step 3), no checks: crop mode over the photo (a 4:5 box), the section with Custom chosen, the straighten
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-12-01_window_crop-" + widen(std::string(what) + "-" + tag) + L"_plan15c-task5.png")).wstring());
        };
        const double dpr = w->devicePixelRatioF();
        const auto picture = [&](const char* what) {
            idle_ok();
            wait_zoom_text_gone(*w);
            std::optional<NavImage> frame;
            w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
            const bool got = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return got && window_image(*w, dpr, &*frame).save(name(what));
        };
        bool ok = true;
        key(Qt::Key_R);
        w->choose_aspect(3);   // 4 x 5
        ok = picture("mode") && ok;
        panel.slider("crop_angle")->on_value(7.0, false, false);
        ok = picture("straighten") && ok;
        key(Qt::Key_Return);
        cp->aspect_box()->setCurrentIndex(7);
        cp->aspect_box()->activated(7);
        ok = picture("panel") && ok;
        print_line(std::string("selftest-crop: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // ---- crop_enter_exit: R, the top bar's button and the section's tool button are one state; Library's R goes to Develop; the view rests; Y is off; the screen is the frame
    {
        Why why;
        why("panel", cp != nullptr);
        w->orient(Act::RotateRight);   // the frame is the turned one: portrait
        idle_ok();
        why("rotated", geo().turn == 1 && steps() == 1);
        key(Qt::Key_R);
        why("r_on", w->crop_mode() && tool->isChecked());
        std::vector<QToolButton*> buttons;
        for (QToolButton* b : w->findChildren<QToolButton*>())
            if (b->defaultAction() == tool) buttons.push_back(b);
        why("two_buttons", buttons.size() >= 2);
        for (QToolButton* b : buttons) {
            b->click();
            settle(40);
            why("button_off", !w->crop_mode() && !tool->isChecked());
            b->click();
            settle(40);
            why("button_on", w->crop_mode() && tool->isChecked());
        }
        idle_ok();
        why("shown_is_turned", w->shown_size() == turned() && turned().width() == w->photo_size().height());
        const auto full = std::find_if(seen.rbegin(), seen.rend(), [&](const FrameTimes& f) { return f.kind == JobKind::Release && f.generation == w->generation(); });
        why("render_turned", full != seen.rend() && full->width == turned().width() && full->height == turned().height());
        const ViewState view0 = w->view();
        w->actual_size();
        w->zoom_to(3);
        w->fit();
        if (w->navigator()->on_point) w->navigator()->on_point(0.3, 0.3);
        why("view_rests", w->view().one_to_one == view0.one_to_one && w->view().zoom == view0.zoom);
        key(Qt::Key_Y);
        why("y_off", !w->view_marks().split && !w->action(Act::BeforeAfter)->isEnabled());
        key(Qt::Key_R);
        why("r_off", !w->crop_mode() && !tool->isChecked() && w->action(Act::BeforeAfter)->isEnabled());
        w->set_mode(Mode::Grid);
        key(Qt::Key_R);
        why("library_r", w->mode() == Mode::Develop && w->crop_mode());
        key(Qt::Key_R);
        check("crop_enter_exit", why.s.empty(), why.s);
    }

    // ---- crop_gestures: a corner drag, an inside drag, the angle slider; each let-go one step, no render while held, the cursors, the box inside the frame
    {
        Why why;
        key(Qt::Key_R);   // on again; geometry: turn 1 only
        idle_ok();
        const QSize f = w->shown_size();
        const size_t s0 = steps(), frames0 = seen.size();
        const QPointF corner = at(f.width(), f.height());
        send_mouse(QEvent::MouseMove, corner);
        why("cursor_corner", w->canvas()->cursor().shape() == Qt::SizeFDiagCursor);
        drag(corner, at(f.width() * 0.6, f.height() * 0.6), /*release=*/false);
        why("held_closed_no_render", rendering_frames_since(frames0) == 0 && w->crop_dragging());
        send_mouse(QEvent::MouseButtonRelease, at(f.width() * 0.6, f.height() * 0.6));
        settle(100);
        why("corner_step", steps() == s0 + 1 && control(s0) == "crop" && !w->crop_dragging());
        why("inside", inside(w->photo_size().width(), w->photo_size().height(), geo()) && geo().w < 1);
        const Rect box = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        const QPointF mid = at((box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2);
        send_mouse(QEvent::MouseMove, mid);
        why("cursor_inside", w->canvas()->cursor().shape() == Qt::OpenHandCursor);
        send_mouse(QEvent::MouseMove, at(f.width() - 3, f.height() - 3));
        why("cursor_outside", w->canvas()->cursor_kind() == CanvasCursor::Rotate);   // plan 25a (P25a-R7): the curved arrow outside the box
        const size_t s1 = steps();
        drag(mid, mid + QPointF(-12, -12), true);
        settle(100);
        why("inside_step", steps() == s1 + 1 && control(s1) == "crop");
        SliderRow* angle = panel.slider("crop_angle");
        why("angle_row", angle != nullptr);
        const size_t s2 = steps(), frames1 = seen.size();
        if (angle) {
            angle->on_value(4.0, true, false);
            angle->on_value(8.0, true, false);
            settle(100);
            why("angle_no_render", rendering_frames_since(frames1) == 0);
            angle->on_value(8.0, false, false);
        }
        settle(100);
        why("angle_step", steps() == s2 + 1 && control(s2) == "crop_angle" && geo().angle == 8.0 &&
                              inside(w->photo_size().width(), w->photo_size().height(), geo()) && panel.shows(w->settings()));
        // plan 25a (P25a-R6): the square grid while the angle changes, gone kStraightenHold (500 ms) after the last change
        why("grid_after_angle", w->crop_straightening());
        settle(700);
        why("grid_gone", !w->crop_straightening());
        {   // plan 25a (P25a-R7): a drag outside the box turns the picture by the angle the pointer swept about the box's centre; one step at the let-go
            const Rect b = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            const double cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2, r = (b.x1 - cx) + 0.15 * f.width();
            const double a0 = geo().angle, t = 10 * std::numbers::pi / 180;
            const QPointF from = at(cx + r, cy), to = at(cx + r * std::cos(t), cy + r * std::sin(t));
            const size_t s3 = steps(), frames2 = seen.size();
            drag(from, to, /*release=*/false);
            settle(60);
            why("rotate_grid_held", w->crop_dragging() && w->crop_straightening());
            why("rotate_no_render", rendering_frames_since(frames2) == 0);
            send_mouse(QEvent::MouseButtonRelease, to);
            settle(100);
            why(("rotate_step:" + std::to_string(geo().angle) + " from " + std::to_string(a0)).c_str(),
                steps() == s3 + 1 && control(s3) == "crop_angle" && std::abs(geo().angle - (a0 + 10)) < 0.05 && !w->crop_dragging() &&
                    inside(w->photo_size().width(), w->photo_size().height(), geo()) && panel.shows(w->settings()));
            why("rotate_box_turned", w->crop_state().g.angle == geo().angle);   // the box shown (and the next gesture's start) is the turned one
            wait_idle();   // a press is taken only once the turned picture is on screen (crop_press)
            // the turn changed the box and the fitted view: the points outside the box are found again
            const Rect b2 = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            const double cx2 = (b2.x0 + b2.x1) / 2, cy2 = (b2.y0 + b2.y1) / 2, r2 = (b2.x1 - cx2) + 0.15 * w->shown_size().width();
            const QPointF from2 = at(cx2 + r2, cy2), to2 = at(cx2 + r2 * std::cos(t), cy2 + r2 * std::sin(t));
            const size_t s4 = steps();
            send_mouse(QEvent::MouseButtonPress, from2);
            send_mouse(QEvent::MouseButtonRelease, from2);
            settle(60);
            why("rotate_none", steps() == s4);
            // Ctrl+Z with the rotate held: the let-go first (one step), then that step undone (Review Focus 4)
            const Geometry before = geo();
            const size_t p0 = pos();
            drag(from2, to2, /*release=*/false);
            why("rotate_undo_held", w->crop_dragging());
            key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
            why("rotate_undo", !w->crop_dragging() && geo() == before && pos() == p0 && steps() == s4 + 1 && w->history().can_redo());
            send_mouse(QEvent::MouseButtonRelease, to2);
            settle(100);
            key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
            settle(60);
        }
        check("crop_gestures", why.s.empty(), why.s);
    }

    // ---- crop_keys: Enter, Esc, X, A, Ctrl+[ ], Ctrl+Alt+R; a commit past a bound is clamped
    {
        Why why;
        const size_t s0 = steps();
        key(Qt::Key_Return);
        why("enter", !w->crop_mode() && steps() == s0);
        key(Qt::Key_R);
        const Geometry entry = geo();
        const QSize f = w->shown_size();
        const Rect box = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(box.x0, box.y0), at(box.x0 + 40, box.y0 + 40), true);
        settle(100);
        why("esc_changed", steps() == s0 + 1 && geo() != entry);
        key(Qt::Key_Escape);
        why("esc", !w->crop_mode() && steps() == s0 + 2 && control(s0 + 1) == "crop_cancel" && geo() == entry);
        key(Qt::Key_R);
        key(Qt::Key_Escape);
        why("esc_none", !w->crop_mode() && steps() == s0 + 2);
        {   // plan 25a final review: a turn held on past half a turn stays at the bound; Esc while held puts the committed angle back, no step, no grid left
            key(Qt::Key_R);
            wait_idle();
            const Geometry entry2 = geo();
            const Rect b = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            const double cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2, r = (b.x1 - cx) + 0.15 * w->shown_size().width();
            send_mouse(QEvent::MouseButtonPress, at(cx + r, cy));
            QPointF last = at(cx + r, cy);
            for (int i = 1; i <= 22; ++i) {   // 220 degrees clockwise in 10-degree moves
                const double t = i * 10 * std::numbers::pi / 180, rr = 0.5 * std::min(b.x1 - cx, b.y1 - cy);
                last = at(cx + rr * std::cos(t), cy + rr * std::sin(t));
                QMouseEvent* e = mouse(w->canvas(), QEvent::MouseMove, last);
                QCoreApplication::sendEvent(w->canvas(), e);
                delete e;
            }
            settle(60);
            why(("rotate_sweep_bound:" + std::to_string(geo().angle)).c_str(), w->crop_dragging() && geo().angle == 45.0);
            why("rotate_box_held", w->crop_state().g.angle == geo().angle);
            const size_t s5 = steps();
            key(Qt::Key_Escape);
            why("esc_rotate", !w->crop_mode() && !w->crop_dragging() && steps() == s5 && geo() == entry2);
            send_mouse(QEvent::MouseButtonRelease, last);
            settle(700);   // past kStraightenHold (500 ms) of the last change
            key(Qt::Key_R);
            why("esc_rotate_no_grid", w->crop_mode() && !w->crop_straightening());
            key(Qt::Key_Escape);
            why("esc_rotate_none", !w->crop_mode() && steps() == s5);
        }
        key(Qt::Key_R);
        const Geometry before_x = geo();
        const auto flag_before = w->history().meta().flag;
        key(Qt::Key_X);
        why("x_swaps", w->crop_mode() && geo() != before_x && control(steps() - 1) == "crop_aspect" && w->history().meta().flag == flag_before);
        {   // final review F2: Photo > Set Flag > Rejected in the mode rejects (X is the box's turn there, not the menu's), the box stays; X still turns it
            const Geometry g_menu = geo();
            const size_t s_menu = steps();
            w->action(Act::FlagReject)->trigger();
            settle(60);
            why("menu_rejects", w->crop_mode() && w->history().meta().flag == Flag::Reject && geo() == g_menu && !(steps() > s_menu && control(steps() - 1) == "crop_aspect"));
            w->action(Act::FlagNone)->trigger();
            settle(60);
            key(Qt::Key_X);
            why("x_swaps_again", w->crop_mode() && geo() != g_menu && control(steps() - 1) == "crop_aspect" && w->history().meta().flag == Flag::None);
        }
        const bool lock0 = w->crop_lock();
        key(Qt::Key_A);
        why("a_lock", w->crop_lock() == !lock0 && load_app_config(app_json).crop_lock == !lock0);
        key(Qt::Key_A);
        key(Qt::Key_R);
        key(Qt::Key_X);
        why("x_outside", !w->crop_mode() && w->history().meta().flag == Flag::Reject);
        key(Qt::Key_U);
        const int turn0 = geo().turn;
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketRight));
        why("ctrl_right", geo().turn == (turn0 + 1) % 4);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketLeft));
        why("ctrl_left", geo().turn == turn0);
        const size_t s1 = steps();
        key(QKeyCombination(Qt::ControlModifier | Qt::AltModifier, Qt::Key_R));
        why("ctrl_alt_r", geo() == Geometry{} && steps() == s1 + 1 && control(s1) == "crop_reset");
        // T2-M1: a geometry past its bounds is never a step
        Geometry bad;
        bad.angle = 99, bad.w = 5, bad.cx = -3;
        RenderSettings s = w->settings();
        s.geometry = bad;
        panel.set_settings(s);
        w->settings_changed(s, Change{"crop"});
        why("clamped", geo() == clamped_geometry(bad) && w->history().current().geometry == clamped_geometry(bad));
        // plan 25a (P25a-R4): picking an aspect turns the lock on and saves it
        w->set_crop_lock(false);
        const bool unlocked = !w->crop_lock() && !load_app_config(app_json).crop_lock;
        w->choose_aspect(int(AspectPreset::Original));
        why("aspect_locks", unlocked && w->crop_lock() && load_app_config(app_json).crop_lock);
        check("crop_keys", why.s.empty(), why.s);
    }

    // ---- crop_ghost (fix round 1, I1, I2): a drag with no net change makes no step and keeps the redo tail; Ctrl+Z with a handle held ends the drag as its let-go first
    {
        Why why;
        key(QKeyCombination(Qt::ControlModifier | Qt::AltModifier, Qt::Key_R));
        key(Qt::Key_R);
        idle_ok();
        const QSize f = w->shown_size();
        const Rect box = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(box.x1, box.y1), at(box.x1 - 150, box.y1 - 100), true);   // a step to undo
        settle(100);
        const size_t n = steps();
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        why("undone", pos() == n - 1 && w->history().can_redo());
        const Geometry g0 = geo();
        const Rect b0 = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(b0.x1, b0.y1), at(b0.x1 - 60, b0.y1 - 40), false);   // out ...
        {
            QMouseEvent* e = mouse(w->canvas(), QEvent::MouseMove, at(b0.x1, b0.y1));   // ... and back, the button held
            QCoreApplication::sendEvent(w->canvas(), e);
            delete e;
        }
        send_mouse(QEvent::MouseButtonRelease, at(b0.x1, b0.y1));
        settle(100);
        why(("round_trip_no_step:" + std::to_string(steps()) + "/" + std::to_string(n) + " pos" + std::to_string(pos()) + " redo" + std::to_string(w->history().can_redo()) + " geo" + std::to_string(geo() == g0) + " w" + std::to_string(geo().w - g0.w)).c_str(), steps() == n && pos() == n - 1 && w->history().can_redo() && geo() == g0);
        drag(at(b0.x1, b0.y1), at(b0.x1 + 40, b0.y1 + 30), true);   // the box is flush with the frame: outwards is clamped to the same box
        settle(100);
        why("clamped_no_step", steps() == n && pos() == n - 1 && w->history().can_redo());
        // Ctrl+Z with a handle held: the drag ends as its let-go (one step), then the undo takes that step back; the later let-go changes nothing
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
        const Geometry before = geo();
        const size_t s0 = steps(), p0 = pos();
        const Rect b2 = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(b2.x1, b2.y1), at(b2.x1 - 100, b2.y1 - 70), false);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        why("held_undo", !w->crop_dragging() && geo() == before && pos() == p0 && steps() == s0 + 1 && w->history().can_redo());
        send_mouse(QEvent::MouseButtonRelease, at(b2.x1 - 100, b2.y1 - 70));
        settle(100);
        why("held_release_nothing", geo() == before && pos() == p0 && steps() == s0 + 1 && w->history().can_redo());
        (void)f;
        key(Qt::Key_R);
        check("crop_ghost", why.s.empty(), why.s);
    }

    // ---- crop_undo_mix (Review 3): rotate, crop, angle, Esc, Ctrl+Z x3, Ctrl+Y x2; another photo ends the mode and keeps its geometry
    {
        Why why;
        key(QKeyCombination(Qt::ControlModifier | Qt::AltModifier, Qt::Key_R));
        const size_t base = steps();
        const auto expect = [&](const char* name, const Geometry& g) {
            why(name, geo() == g && panel.shows(w->settings()) && panel.settings().geometry == g);
        };
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketRight));
        const Geometry g1 = geo();
        key(Qt::Key_R);
        idle_ok();
        const Rect box = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(box.x1, box.y1), at(box.x1 - 120, box.y1 - 120), true);
        settle(100);
        const Geometry g2 = geo();
        panel.slider("crop_angle")->on_value(6.0, false, false);
        settle(100);
        const Geometry g3 = geo();
        key(Qt::Key_Escape);
        why("steps4", steps() == base + 4 && geo() == g1 && !w->crop_mode());
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        expect("z1", g3);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        expect("z2", g2);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        expect("z3", g1);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
        expect("y1", g2);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
        expect("y2", g3);
        // a photo change while in the mode, after a let-go: the mode ends, the geometry is on the record
        key(Qt::Key_R);
        idle_ok();
        const Rect b2 = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(b2.x0, b2.y0), at(b2.x0 + 50, b2.y0 + 50), true);
        settle(100);
        const Geometry shown = geo();
        key(Qt::Key_Right);
        loaded();
        why("next_off", !w->crop_mode() && !tool->isChecked() && w->generation() > 1);
        const std::optional<PhotoRecord> rec = w->edits()->load(PA);
        why("record", rec && rec->position > 0 && rec->steps[rec->position - 1].settings.geometry == shown);
        key(Qt::Key_Left);
        loaded();
        check("crop_undo_mix", why.s.empty(), why.s);
    }

    // ---- crop_panel: Crop & Rotate first (after the Histogram), the aspect names, W : H only for Custom, the section's reset, Angle's double press
    {
        Why why;
        const SectionHeader* first = nullptr;
        for (QToolButton* b : w->right_panel()->findChildren<QToolButton*>())
            if (const auto* h = dynamic_cast<const SectionHeader*>(b))
                if (!first || h->mapTo(w->right_panel(), QPoint(0, 0)).y() < first->mapTo(w->right_panel(), QPoint(0, 0)).y()) first = h;
        why("first_section", first && first->title() == Str::SecCrop);
        for (const Lang l : {Lang::En, Lang::Ko}) {
            w->set_ui_language(l);
            bool names = cp->aspect_box()->count() == 8;
            for (int i = 0; names && i < 8; ++i) names = cp->aspect_box()->itemText(i) == qtr(Str(int(Str::AspectOriginal) + i));
            why(l == Lang::En ? "names_en" : "names_ko", names);
        }
        w->set_ui_language(Lang::En);
        why("custom_hidden", !cp->custom_row()->isVisible());
        cp->aspect_box()->setCurrentIndex(7);
        cp->aspect_box()->activated(7);
        settle(60);
        why("custom_shown", cp->custom_row()->isVisible() && w->crop_aspect() == AspectPreset::Custom);
        cp->aspect_box()->setCurrentIndex(2);
        cp->aspect_box()->activated(2);
        settle(60);
        why("custom_hidden_again", !cp->custom_row()->isVisible() && w->crop_aspect() == AspectPreset::R1x1 && control(steps() - 1) == "crop_aspect");
        const double ratio = double(w->shown_size().width()) / w->shown_size().height();
        why("one_by_one", w->shown_size().width() > 0 && std::abs(ratio - 1.0) < 0.01);
        RenderSettings s = w->settings();
        s.exposure_ev = 1.0;
        panel.set_settings(s);
        w->settings_changed(s, Change{"exposure_ev"});
        const size_t n = steps();
        if (QWidget* r = panel.reset_widget("crop")) static_cast<QToolButton*>(r)->click();
        settle(100);
        why("crop_reset", steps() == n + 1 && control(n) == "crop_reset" && geo() == Geometry{} && w->settings().exposure_ev == 1.0);
        panel.slider("crop_angle")->on_value(10.0, false, false);
        const size_t m = steps();
        panel.slider("crop_angle")->on_reset();
        settle(60);
        why("angle_double", steps() == m + 1 && geo().angle == 0.0);
        check("crop_panel", why.s.empty(), why.s);
    }

    // ---- crop_final (final review F5, F6, F7): Esc after a Ctrl+Z past the mode's entry makes no step; a press held across the mode's end is no click-zoom; a Custom
    // field left unchanged makes no step
    {
        Why why;
        if (!w->crop_mode()) key(Qt::Key_R);
        CropPanel* cp = panel.crop();
        why("panel", cp != nullptr);
        if (cp) {
            cp->aspect_box()->setCurrentIndex(7);
            cp->aspect_box()->activated(7);
            settle(60);
            cp->on_custom(5.0, 4.0);
            settle(60);
            const bool lock_was = w->crop_lock();
            if (lock_was) key(Qt::Key_A);   // free: the drag below leaves a box that is not 5 : 4
            const Rect b = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            drag(at(b.x0, b.y0), at(b.x0 + 60, b.y0 + 10), true);
            settle(100);
            const size_t n = steps();
            const Geometry g = geo();
            cp->on_custom(5.0, 4.0);   // the field lost focus with the same numbers
            settle(60);
            why("custom_unchanged_no_step", steps() == n && geo() == g);
            if (lock_was) key(Qt::Key_A);
        }
        w->set_crop_mode(false);
        const size_t s0 = steps();
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketRight));
        why("rotated_outside", steps() == s0 + 1 && !w->crop_mode());
        key(Qt::Key_R);
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));   // past the entry
        const size_t p0 = pos();
        key(Qt::Key_Escape);
        why("esc_below_entry", !w->crop_mode() && steps() == s0 + 1 && pos() == p0 && w->history().can_redo());
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Y));
        key(Qt::Key_R);
        const Rect b2 = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        drag(at(b2.x1, b2.y1), at(b2.x1 - 50, b2.y1 - 30), false);   // a handle held ...
        key(Qt::Key_R);                                              // ... when the mode ends
        send_mouse(QEvent::MouseButtonRelease, at(b2.x1 - 50, b2.y1 - 30));
        settle(60);
        why("held_across_end_no_zoom", !w->crop_mode() && !w->view().one_to_one);
        // F3 (option b): an Angle drag outside the mode turns it on for the drag (Views, no render), its let-go is one step and the mode is off again; Esc in it makes
        // no step; Ctrl+Z after it takes the one step back
        if (SliderRow* angle = panel.slider("crop_angle")) {
            const size_t a0 = steps(), frames0 = seen.size();
            const double was = geo().angle;
            angle->on_value(was + 3.0, true, false);
            angle->on_value(was + 6.0, true, false);
            settle(100);
            why("angle_drag_mode_on", w->crop_mode() && steps() == a0 && rendering_frames_since(frames0) <= 1);   // at most the mode's own full render
            angle->on_value(was + 6.0, false, false);
            settle(100);
            why("angle_drag_one_step", !w->crop_mode() && steps() == a0 + 1 && control(a0) == "crop_angle" && geo().angle == was + 6.0);
            key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
            why("angle_drag_undo", steps() == a0 + 1 && pos() == a0 && geo().angle == was);
            angle->on_value(was + 2.0, true, false);
            key(Qt::Key_Escape);
            why("angle_drag_esc", !w->crop_mode() && steps() == a0 + 1 && pos() == a0);
            angle->on_value(was + 2.0, false, false);
            settle(100);
        }
        check("crop_final", why.s.empty(), why.s);
    }

    // ---- crop_copy_paste: Crop is off in the Copy window at first, checked it moves the geometry; the preset window has no Crop box
    {
        Why why;
        key(QKeyCombination(Qt::ControlModifier | Qt::AltModifier, Qt::Key_R));
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketRight));
        const Geometry copied = geo();
        bool unchecked_at_first = false;
        w->show_copy_dialog = [&](CopyDialog& d) {
            unchecked_at_first = !(d.mask() & (CopyMask(1) << unsigned(CopyGroup::Crop)));
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Crop)).replace(QLatin1Char('&'), QStringLiteral("&&"))) c->setChecked(true);
            return true;
        };
        w->copy_settings(true);
        why("unchecked", unchecked_at_first);
        open_at(1);
        why("b_plain", geo() == Geometry{});
        w->paste_settings();
        pump_until([&] { return geo() == copied; }, Clock::now() + std::chrono::seconds(30));
        why("pasted", geo() == copied);
        bool has_crop_box = true;
        w->show_copy_dialog = [&](CopyDialog& d) {
            has_crop_box = false;
            for (QCheckBox* c : d.findChildren<QCheckBox*>())
                if (c->text() == qtr(copy_group_title(CopyGroup::Crop)).replace(QLatin1Char('&'), QStringLiteral("&&"))) has_crop_box = true;
            return false;
        };
        w->save_as_preset();
        why("preset_no_crop", !has_crop_box);
        check("crop_copy_paste", why.s.empty(), why.s);
    }

    // ---- crop_reset (T2-I1): Reset Settings and the panel's Reset bring the geometry to identity, each one step, Ctrl+Z restores the crop
    {
        Why why;
        const Geometry cropped = geo();
        const size_t n = steps();
        w->action(Act::ResetSettings)->trigger();
        pump_until([&] { return steps() == n + 1; }, Clock::now() + std::chrono::seconds(30));
        settle(100);
        why("reset_settings", steps() == n + 1 && geo() == Geometry{});
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        pump_until([&] { return geo() == cropped; }, Clock::now() + std::chrono::seconds(30));
        why("undo_reset_settings", geo() == cropped && pos() == n);
        const size_t m = pos();
        panel.reset_photo();
        settle(100);
        why("panel_reset", pos() == m + 1 && geo() == Geometry{});
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
        why("undo_panel_reset", geo() == cropped);
        check("crop_reset", why.s.empty(), why.s);
    }

    // ---- crop_bypass (T3-R1): `\` and the split's left side of a cropped photo are as big as the crop
    {
        Why why;
        {
            RenderSettings fs = w->settings();
            fs.film = "kodak_portra_400";   // `\` means something with a film
            panel.set_settings(fs);
            w->settings_changed(fs, Change{"film"});
        }
        idle_ok();
        const PxSize want = geometry_size(w->photo_size().width(), w->photo_size().height(), geo());
        const size_t n = seen.size();
        w->before_film(true);
        settle(500);
        const auto last = std::find_if(seen.rbegin(), seen.rend() - long(n), [&](const FrameTimes& f) { return f.kind != JobKind::Card && f.kind != JobKind::Thumb && f.width > 0; });
        if (last != seen.rend() - long(n))
            why(("bypass_size:" + std::to_string(last->width) + "x" + std::to_string(last->height) + " want " + std::to_string(want.w) + "x" +
                 std::to_string(want.h) + " kind " + std::to_string(int(last->kind))).c_str(), last->width == want.w && last->height == want.h);
        else
            why("bypass_frame", false);
        w->before_film(false);
        settle(300);
        ViewMarks m = w->view_marks();
        m.split = true;
        w->set_view_marks(m);
        idle_ok();
        const auto sp = std::find_if(seen.rbegin(), seen.rend(), [&](const FrameTimes& f) { return f.split && f.width > 0; });
        why("split_size", sp != seen.rend() && sp->width == want.w && sp->height == want.h && sp->before_rendered);
        m.split = false;
        w->set_view_marks(m);
        check("crop_bypass", why.s.empty(), why.s);
    }

    // ---- crop_embedded (T4-I1): R while the embedded preview is still on screen: the mode comes on, the full render follows in the frame
    {
        Why why;
        click_cell_of(w->filmstrip(), 0);
        key(Qt::Key_R);
        why("on_early", w->crop_mode() && tool->isChecked());   // pinned: the mode comes on at once (the render thread draws no marks on the embedded picture) ...
        loaded();
        idle_ok();
        why("on_after_load", w->crop_mode() && errors == 0);   // ... and R is not pressed a second time: it is still on once the full render is in
        const auto full = std::find_if(seen.rbegin(), seen.rend(), [&](const FrameTimes& f) { return (f.kind == JobKind::Load || f.kind == JobKind::Release || f.kind == JobKind::View) && f.generation == w->generation() && f.width > 0; });
        why("frame_turned", full != seen.rend() && full->width == turned().width() && full->height == turned().height());
        key(Qt::Key_R);
        check("crop_embedded", why.s.empty(), why.s);
    }

    // ---- crop_shift (plan 34): Shift held during a corner or edge drag keeps the photo's own ratio (a portrait frame here), over a lock and
    // another aspect, which stay; pressed or let go in the middle of a drag it changes the box at once; one step a drag
    {
        Why why;
        const auto ratio = [&] {   // the box on screen, width : height
            const Rect b = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            return (b.x1 - b.x0) / (b.y1 - b.y0);
        };
        const auto shift_key = [&](bool down) {   // as Windows and Qt: while the key's event is delivered the state is still the one before it
            w->set_shift_for_test(!down);
            QKeyEvent e(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Shift, down ? Qt::ShiftModifier : Qt::NoModifier);
            QCoreApplication::sendEvent(w->canvas(), &e);
            w->set_shift_for_test(down);
        };
        key(Qt::Key_R);
        idle_ok();
        key(QKeyCombination(Qt::ControlModifier | Qt::AltModifier, Qt::Key_R));
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketLeft));
        idle_ok();
        const double original = double(turned().width()) / turned().height();
        why("portrait", w->crop_mode() && original < 1);
        const auto fits = [&](double r) { return std::abs(r - original) < 0.01 || std::abs(r - 1 / original) < 0.01; };
        for (int hit = 0; hit < 8; ++hit) {   // four corners, then left, right, top, bottom, each from the whole frame
            w->set_crop_view(AspectPreset::R1x1, true, 1, 1);
            const Rect b = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
            const double mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2;
            const double xs[] = {b.x0, b.x1, b.x0, b.x1, b.x0, b.x1, mx, mx};
            const double ys[] = {b.y0, b.y0, b.y1, b.y1, my, my, b.y0, b.y1};
            const QPointF from = at(xs[hit], ys[hit]);
            const QPointF to = at(xs[hit] + (mx - xs[hit]) * 0.6, ys[hit] + (my - ys[hit]) * 0.3);   // inwards
            const size_t p0 = pos();
            w->set_shift_for_test(true);
            drag(from, to, true);
            settle(60);
            why(("ratio" + std::to_string(hit) + ":" + std::to_string(ratio())).c_str(), fits(ratio()));
            why(("step" + std::to_string(hit)).c_str(), pos() == p0 + 1 && control(p0) == "crop");
            why(("kept" + std::to_string(hit)).c_str(), w->crop_aspect() == AspectPreset::R1x1);
            key(QKeyCombination(Qt::ControlModifier, Qt::Key_Z));
            idle_ok();
        }
        w->set_crop_view(AspectPreset::R1x1, false, 1, 1);
        const QSize f = w->shown_size();
        const size_t p0 = pos();
        const QPointF to = at(f.width() * 0.9, f.height() * 0.5);
        w->set_shift_for_test(false);
        drag(at(f.width(), f.height()), to, false);
        const double free_ratio = ratio();
        why("free", !fits(free_ratio));
        shift_key(true);
        why("pressed", fits(ratio()));
        shift_key(false);
        why("let_go", std::abs(ratio() - free_ratio) < 1e-9);
        shift_key(true);
        send_mouse(QEvent::MouseButtonRelease, to);
        settle(100);
        why("one_step", pos() == p0 + 1 && !w->crop_dragging() && !w->crop_lock());
        w->set_shift_for_test(std::nullopt);
        key(Qt::Key_R);
        check("crop_shift", why.s.empty(), why.s);
    }

    // ---- crop_close: a drag held at the close is one step on the record
    {
        Why why;
        open_at(1);
        key(Qt::Key_R);
        idle_ok();
        const size_t n = steps();
        const QSize f = w->shown_size();
        const Rect box = crop_box(w->photo_size().width(), w->photo_size().height(), w->crop_state());
        (void)f;
        drag(at(box.x0, box.y0), at(box.x0 + 80, box.y0 + 60), /*release=*/false);
        const bool held = w->crop_dragging();
        why("held", held);
        const bool closed = close();
        why("closed", closed);
        if (const std::string up = start(false); !up.empty()) {
            why("reopen", false);
        } else {
            const std::optional<PhotoRecord> rec = w->edits()->load(PB);
            why(("saved_step:" + (rec ? std::to_string(rec->steps.size()) + " want " + std::to_string(n + 1) + " " + (rec->steps.empty() ? std::string() : std::string(rec->steps.back().control)) : std::string("norecord"))).c_str(),
                rec && rec->steps.size() == n + 1 && !rec->steps.back().settings.geometry.identity() && std::string(rec->steps.back().control) == "crop");
        }
        check("crop_close", why.s.empty(), why.s);
    }

    const bool cc0_same = listing(cc0) == cc0_before;
    check("config", config_stamp() == stamp_before && cc0_same && errors == 0);
    close();
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
