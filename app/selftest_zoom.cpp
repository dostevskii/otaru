#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QHideEvent>
#include <QImage>
#include <QMenu>
#include <QPixmap>
#include <QToolButton>
#include <QWindow>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/loader.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "display/canvas.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// --selftest-zoom <photo> [--out <png>] (P8-R9): the app as in normal use, shown without activation over the screen's
// work area, a RealMouseGuard on it (ignored: the real cursor's events dropped, not a check). Once the photo's film
// render (Load) is on screen, Qt mouse events are sent to the canvas (logical px; d =
// QApplication::startDragDistance(), dpr the canvas's). After every step that posts a View, its View frame is waited
// for. P is the canvas centre + (20, 10).
// - cursor_fit: a hover at P (on the image): ZoomIn, a bitmap cursor of kCursorSize logical px on the widget and on its
//   native window. cursor_off: a hover 2 px inside the canvas's left edge, off the image (the letterbox or the fit
//   inset): Arrow; n/a when that point is on the image.
// - click_in (P8-R20, Lightroom): a press and let-go at q: 100 % with the centre anchor_on(the image point under q, q),
//   that image point under q again (image_at within 1e-6), OpenHand. q is P, or halfway to the canvas centre (at most 8
//   times) while 100 % anchored at it would be clamped. --out: then this 100 % window picture (capture_canvas,
//   window_image at the window's pixel ratio).
// - drag (Review Focus 1, 2): a press, a move of (d + 10, 0) (ClosedHand while it is held), the let-go: still 100 %,
//   centre_x lower by (d + 10) x dpr, OpenHand. Then the same press and move, its let-go never coming: a
//   WindowDeactivate sent to the window ends it (not dragging, OpenHand, still 100 %: no click).
// - jitter: at 100 % a press, a move of (d - 1, 0), the let-go: fitted (a click); again from fitted: 100 %.
// - fit_drag: fitted (Fit), a press, a move of (d + 10, 0), the let-go: still fitted, and no View frame in 300 ms.
// - edge: fitted, a click where the image point (10, 10) is drawn: the centre is anchor_on's clamped one, which differs
//   on both axes from the unclamped image point - pressed point + canvas / 2.
// - keys: Fit, then 100% (Act::ActualSize): OpenHand; Fit: ZoomIn when the last mouse position is on the image, else
//   Arrow; a press on the Navigator at point_at(0.5, 0.5): 100 %, OpenHand; a click on the canvas: fitted.
// - undo: history().steps() and the History's rows as they were after the open (zoom and pan make no step).
// - preview (Review Focus 5): a copy of the photo, not held decoded, opened; once its Preview frame is shown and before its Load, a
//   click at P: 100 % anchored at P (anchor_on) by the RAW's size; when the Load is then shown, still 100 % around the
//   same centre. A Load shown first is WRONG.
// - reopen (Review Focus 5): at 100 %, that copy opened again: fitted at once; once its Preview (or Load) is
//   shown, the cursor follows the last mouse position: ZoomIn on the image, else Arrow.
// Task 7 fix round 1:
// - threshold: d must be Windows' drag threshold (drag_threshold(), which main() hands to Qt); "(WRONG: ...)" after
//   the number when it is not.
// - cursor_fit also builds the magnifier at 100, 125, 150 and 200 %: its ink (alpha) box at most 21 logical px each
//   way, and the "+" bars centred on the device pixel Qt makes of its hot spot (each bar's ink-weighted centre, taken
//   across it beside the crossing, within 0.1 px of that pixel's centre).
// - buttons: in keys, the Navigator header's Fit / 100% show the current view: its button's ButtonText is text, the
//   other's secondaryText, at fit and at 100 % (the View menu and the Navigator).
// Task 10 (P8-R17):
// - theme_canvas: first of all, fitted after the film render, the canvas as capture_canvas reads it: at q, 2 logical
//   px inside its left edge on its middle row (off the image: the fit inset's band, else WRONG(on_image)), the theme's
//   own surround (P8-R19: its panel's grey; P9-R25: Dark Gray's #161616 kept, its panel now #282828); at (0, middle
//   row), its left edge, the theme's wall (the card's colours do not pass the monitor LUT,
//   canvas.comp). In Dark Gray, then Light Gray (Settings › Theme, the next View frame's), then Dark Gray again.
// - lost_move: at 100 % a press, then a move with the button up (its let-go went elsewhere): not dragging and no pan;
//   the next press and let-go is a click (fitted).
// - hide: fitted, a press, a QHideEvent sent to the canvas (it stays shown), the let-go: no click (still fitted).
// - early: in reopen, once the photo's size is known (photo_size) and before its first picture is presented, with the
//   mouse on the image: the arrow, and a click does nothing.
// - load_fail: a copy of the photo cut at 99 % of its length, written beside the exe (under build\) and deleted
//   after: once its size is known, the View menu's 100%; its decode fails: fitted, the arrow, no photo.
//   n/a when the cut copy decodes after all (a format whose loader pads a short read, as ARW2's does; the CC0 sample);
//   gui_zoom's ctest fails on n/a, so its photo always proves the path.
// Task 11 (P8-R19; pre-flight F27-F29):
// - surround: right after theme_canvas, fitted, Dark Gray; popup_menu (empty in a self-test window, F28) replaced by a
//   recorder of the menu and its point, so no real menu shows; app.json is a scratch file beside the exe (under
//   build\). The menu holds the five presets in order (this language's texts, checkable, one exclusive group). A
//   QContextMenuEvent sent at theme_canvas's q (off the image): one record, surround_menu() at mapToGlobal(q), Dark
//   Gray ticked. Fix round 1 (M1): a press sent to the (unshown) menu at the canvas centre, outside the menu, leaves
//   it with WA_NoMouseReplay (that press would only close it, not zoom). At the canvas centre (on the image), fitted
//   and at 100 %: a record of the open photo's cell menu (Show in Explorer in it, spec 6.89 3), the view and surround kept; then Fit. White, Medium Gray, Black (their actions):
//   surround() each, and once its View is shown the canvas's q pixel 0xFFFFFF, 0x777777, 0x000000 and its left edge
//   the wall (fix round 1, I1: after White the scratch file already has "surround_dark_gray":"white"); the history's
//   steps and position unchanged. --out: the fitted window with White and Medium Gray as X-white.png, X-medium.png.
//   Light Gray (the theme): its own surround, q its panel; Dark Gray again: Black. Light Gray's set to White while
//   Dark Gray shows (as main restores it): the current one stays Black. In early, a right click at q records nothing
//   either. After the close the scratch file has "surround_dark_gray":"black" and "surround_light_gray":"white", and
//   the user's app.json is untouched.
// Task 16 (P8-R28, owner feedback 13-9), after undo, fitted:
// - level300: a press and let-go on the Navigator header's 300%: 300 % (view().zoom 3) around the image centre
//   (clamped), click_zoom() 3, the 300% button's ButtonText text and Fit's and 100%'s secondaryText, OpenHand. A click
//   on the canvas: fitted. A click at P again: 300 %, the image point pressed under P within 1 device px. A drag of
//   (30, 0) device px: the centre 10 image px lower. A press on the Navigator at point_at(0.45, 0.6): still 300 %,
//   that point centred (clamped). The 100% button: 100 % around the same centre (clamped), click_zoom() 1. Fitted, a
//   click: 100 %. Fitted again, set_click_zoom(3) as main restores app.json's: a click goes to 300 %. After each of
//   these steps, history().steps() and position() as at its start (fix round 1); a failed part is named, "<part>_undo"
//   when only the history moved.
// - nearest: at 300 %, the canvas read back (capture_canvas): in its 60 x 60 device px centre the share of pixels equal
//   to their left or right neighbour, at least 0.95 (nearest neighbour repeats each pixel 3 times; bilinear blends a
//   textured photo). --out: that 300 % window as X-300.png.
// - rgb (spec item 144): the mouse at P: the top bar's readout is the mean of the film render's pixels (read back at the Load) under that
//   device pixel, 0 to 255, fitted and at 100 % and 300 %; off the image and after a Leave it is empty. ms: the longest wait for a value.
// Exit 0 when every part passes, 2 when the photo cannot be loaded, else 1 (a wait that timed out is WRONG).
int selftest_zoom(const Options& o) {
    const auto deadline = Clock::now() + std::chrono::seconds(80);
    constexpr auto kWait = std::chrono::seconds(5);   // for one frame
    Clock::time_point last_view{};   // the newest View frame presented (its job's post time)
    uint64_t preview_of = 0, load_of = 0;   // the newest generation whose Preview / Load frame was presented
    std::wstring error;
    struct Popup {
        QMenu* menu;
        QPoint at;
    };
    std::vector<Popup> popups;   // popup_menu's calls (surround): declared first, so it outlives the window
    const auto stamp_before = config_stamp();
    MainWindow w(/*activate=*/false);
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-zoom: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    RealMouseGuard guard(&w);
    w.on_frame = [&](const FrameTimes& f) {
        if (f.kind == JobKind::View) last_view = std::max(last_view, f.event);
        if (f.kind == JobKind::Preview) preview_of = std::max(preview_of, f.generation);
        if (f.kind == JobKind::Load) load_of = std::max(load_of, f.generation);
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    w.show();
    cover_work_area(w);
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    std::vector<float> film;   // the Load's full render
    w.renderer()->on_full_pixels = [&film](JobKind k, std::span<const float> px) {
        if (k == JobKind::Load) film.assign(px.begin(), px.end());
    };
    w.open_photo(o.photo);
    if (!ready || !pump_until([&] { return load_of == w.generation() || !error.empty(); }, deadline)) {
        print_line(!error.empty() ? "selftest-zoom: load error: " + narrow(error)
                                  : "selftest-zoom: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }

    CanvasWidget* c = w.canvas();
    const double dpr = c->devicePixelRatioF();
    const int d = QApplication::startDragDistance();
    const bool windows_threshold = drag_threshold() <= 0 || d == drag_threshold();   // main() set Windows' own
    const raw::RawInfo info = raw::read_info(o.photo);
    const int iw = info.width, ih = info.height;
    const QSize s = c->device_size();
    const int inset = int(std::lround(theme::kCanvasInset * dpr));   // as MainWindow sends it to the GPU thread
    const auto at_device = [&](double x, double y) {
        return image_at(w.view(), x, y, iw, ih, s.width(), s.height(), inset);
    };
    const auto at = [&](QPointF p) { return at_device(p.x() * dpr, p.y() * dpr); };
    const auto over_last = [&] {   // the last mouse position on the canvas is on the image
        const std::optional<QPointF> m = c->mouse_device();
        return m && at_device(m->x(), m->y()).has_value();
    };
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, e);
    };
    const auto press = [&](QPointF p) { send(c, mouse(c, QEvent::MouseButtonPress, p)); };
    const auto move = [&](QPointF p) { send(c, mouse(c, QEvent::MouseMove, p)); };
    const auto release = [&](QPointF p) { send(c, mouse(c, QEvent::MouseButtonRelease, p)); };
    const auto click = [&](QPointF p) {
        press(p);
        release(p);
    };
    const auto view_after = [&](Clock::time_point t) {   // a View frame posted at t or later is presented
        return pump_until([&] { return last_view >= t; }, std::min(deadline, Clock::now() + kWait));
    };
    const auto close_to = [](double a, double b) { return std::abs(a - b) <= 1e-6; };
    const auto centred = [&](const ViewState& want) {
        const ViewState& v = w.view();
        return v.one_to_one && close_to(v.centre_x, want.centre_x) && close_to(v.centre_y, want.centre_y);
    };
    // 100 % with image point p under the logical canvas point q (clamped), by the RAW's size.
    const auto anchored = [&](const std::optional<ImagePoint>& p, QPointF q) {
        return p ? anchor_on(ViewState{}, p->x, p->y, q.x() * dpr, q.y() * dpr, iw, ih, s.width(), s.height())
                 : ViewState{};
    };
    // On axis x (else y), that centre is p - q + canvas / 2 itself: no clamp keeps p from staying under q.
    const auto unclamped = [&](const std::optional<ImagePoint>& p, QPointF q, bool x) {
        const ViewState a = anchored(p, q);
        return p && (x ? close_to(a.centre_x, p->x - q.x() * dpr + s.width() / 2.0)
                       : close_to(a.centre_y, p->y - q.y() * dpr + s.height() / 2.0));
    };
    const size_t steps0 = w.history().steps(), rows0 = w.history_list()->rows();
    const QPointF P = QPointF(c->width() / 2.0, c->height() / 2.0) + QPointF(20, 10);

    w.renderer()->on_full_pixels = nullptr;
    std::string rgb = "ok";
    {
        double longest = 0;
        for (const Act a : {Act::Fit, Act::ActualSize, Act::Zoom300, Act::Fit}) {
            const auto from = Clock::now();
            if (w.view().one_to_one != (a != Act::Fit) || a == Act::Zoom300) {
                w.action(a)->trigger();
                view_after(from);
            }
            send(c, new QEvent(QEvent::Leave));
            const bool cleared = !w.rgb_readout()->value();
            const auto moved = Clock::now();
            move(P);
            const bool came = pump_until([&] { return w.rgb_readout()->value().has_value(); }, std::min(deadline, Clock::now() + kWait));
            longest = std::max(longest, std::chrono::duration<double, std::milli>(Clock::now() - moved).count());
            const std::optional<PictureArea> area = area_at(w.view(), P.x() * dpr, P.y() * dpr, iw, ih, s.width(), s.height(), inset);
            if (!cleared || !came || !area || film.size() != size_t(iw) * size_t(ih) * 3) {
                rgb = "WRONG(none)";
                break;
            }
            const auto [x0, x1] = pixels_in(area->x0, area->x1, iw);
            const auto [y0, y1] = pixels_in(area->y0, area->y1, ih);
            std::array<double, 3> sum{};
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                    for (size_t k = 0; k < 3; ++k) sum[k] += film[(size_t(y) * size_t(iw) + size_t(x)) * 3 + k];
            for (size_t k = 0; k < 3; ++k)
                if (std::lround(std::clamp(sum[k] / ((x1 - x0) * (y1 - y0)), 0.0, 1.0) * 255) != (*w.rgb_readout()->value())[k]) rgb = "WRONG(value)";
        }
        move(QPointF(2, c->height() / 2));   // off the image
        if (w.rgb_readout()->value()) rgb = "WRONG(off_image)";
        if (rgb == "ok") rgb = "ok(" + std::to_string(int(std::lround(longest))) + "ms)";
        film = {};
    }

    // theme_canvas: the canvas's surround and edge follow the theme.
    std::string theme_canvas = "ok";
    {
        using theme::ThemeName;
        const int qx = int(std::lround(2 * dpr)), mid = s.height() / 2;
        if (at_device(qx + 0.5, mid + 0.5)) theme_canvas = "WRONG(on_image)";
        for (const ThemeName t : {ThemeName::DarkGray, ThemeName::LightGray, ThemeName::DarkGray}) {
            if (theme_canvas != "ok") break;
            if (style::current_theme() != t)
                w.action(t == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->trigger();
            const theme::Colours& u = theme::colours(t);
            bool ok = false;
            for (const auto until = std::min(deadline, Clock::now() + kWait); !ok && Clock::now() < until;) {   // again: a View drawn before the change may answer
                std::optional<NavImage> n;
                w.capture_canvas([&n](const NavImage& got) { n = got; });
                ok = pump_until([&] { return n.has_value(); }, until) && n->width == s.width() && n->height == s.height() && style::current_theme() == t &&
                     n->bgra[size_t(mid * n->width + qx)] == (0xFF000000u | theme::surround_colour(theme::default_surround(t))) &&
                     n->bgra[size_t(mid * n->width)] == (0xFF000000u | u.wall);
                if (!n) w.capture_canvas([](const NavImage&) {});   // the first must not write into the gone n
            }
            if (!ok) theme_canvas = t == ThemeName::LightGray ? "WRONG(light)" : "WRONG(dark)";
        }
    }

    // surround (P8-R19; pre-flight F27-F29): after theme_canvas (which wants each theme's first surround), fitted, in
    // Dark Gray. popup_menu records the menu and its point instead of showing it.
    std::string surround = "ok";
    const auto fail = [&surround](const char* why) {
        if (surround == "ok") surround = std::string("WRONG(") + why + ")";
    };
    const auto beside = [&](const wchar_t* suffix) {   // X.png -> X<suffix>.png
        return QString::fromStdWString(
            (o.out.parent_path() / (o.out.stem().wstring() + suffix + o.out.extension().wstring())).wstring());
    };
    const std::filesystem::path scratch =
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-zoom-app.json";
    const auto scratch_text = [&scratch] {
        std::ifstream in(scratch, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    std::optional<NavImage> shot;   // the last capture (outlives a capture that comes after its wait timed out)
    const QPoint q(2, c->height() / 2);   // logical; theme_canvas's q
    const auto right_click = [&](QPoint p) {
        QContextMenuEvent e(QContextMenuEvent::Mouse, p, c->mapToGlobal(p));
        QCoreApplication::sendEvent(c, &e);
    };
    {
        using theme::Surround;
        using theme::ThemeName;
        if (w.popup_menu) fail("popup");   // F28: a self-test window opens no menu of its own
        w.popup_menu = [&popups](QMenu& m, QPoint g) { popups.push_back({&m, g}); };
        std::error_code gone;
        std::filesystem::remove(scratch, gone);
        w.config_path = scratch;   // beside the exe (under build\), never the user's app.json
        const QPoint centre(c->width() / 2, c->height() / 2);
        // Once a View posted at `from` or later is shown, the next one: theme_canvas's q pixel `rgb`, its left edge the
        // theme's wall.
        const int qx = int(std::lround(2 * dpr)), mid = s.height() / 2;
        const auto shows = [&](Clock::time_point from, uint32_t rgb) {
            shot.reset();
            if (!view_after(from)) return false;
            w.capture_canvas([&shot](const NavImage& got) { shot = got; });
            return pump_until([&] { return shot.has_value(); }, std::min(deadline, Clock::now() + kWait)) &&
                   shot->width == s.width() && shot->height == s.height() &&
                   shot->bgra[size_t(mid * shot->width + qx)] == (0xFF000000u | rgb) &&
                   shot->bgra[size_t(mid * shot->width)] == (0xFF000000u | style::ui().wall);
        };
        // The menu: the five presets in Lightroom's order, in this language, checkable, in one exclusive group.
        const Surround all[] = {Surround::Black, Surround::White, Surround::DarkGray, Surround::MediumGray,
                                Surround::LightGray};
        QMenu* menu = w.surround_menu();
        bool listed = menu && menu->actions().size() == qsizetype(std::size(all));
        for (size_t i = 0; listed && i < std::size(all); ++i) {
            QAction* a = w.surround_action(all[i]);
            listed = a == menu->actions()[qsizetype(i)] && a->isCheckable() && a->actionGroup() &&
                     a->actionGroup()->isExclusive() && a->actionGroup() == menu->actions()[0]->actionGroup() &&
                     a->text() == qs(tr(Str(int(Str::SurroundBlack) + int(i))));
        }
        if (!listed) fail("menu");
        // Off the photo: the menu at the click, the current surround ticked.
        if (at(QPointF(q))) fail("q_on_image");
        right_click(q);
        if (popups.size() != 1 || popups[0].menu != menu || popups[0].at != c->mapToGlobal(q) ||
            !w.surround_action(Surround::DarkGray)->isChecked())
            fail("empty");
        // Fix round 1 (M1): a press on the canvas that closes the menu only closes it (Qt does not replay it, so the
        // photo does not zoom): the menu's own decision on a press outside it, sent to it unshown.
        QMouseEvent press_out(QEvent::MouseButtonPress, QPointF(-5, -5), QPointF(c->mapToGlobal(centre)),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        if (menu) QCoreApplication::sendEvent(menu, &press_out);
        if (!menu || !menu->testAttribute(Qt::WA_NoMouseReplay)) fail("replay");
        // On the photo, fitted and at 100 % (spec 6.89 3): the open photo's cell menu with Show in Explorer at the
        // click; the view and surround kept.
        if (!at(QPointF(centre))) fail("centre_off_image");
        const ViewState fitted = w.view();
        const auto photo_menu = [&](size_t n) {
            return popups.size() == n && popups[n - 1].menu != menu && popups[n - 1].at == c->mapToGlobal(centre) &&
                   popups[n - 1].menu->actions().contains(w.action(Act::ShowInExplorer));
        };
        right_click(centre);
        if (!photo_menu(2) || w.view().one_to_one || w.view().centre_x != fitted.centre_x ||
            w.view().centre_y != fitted.centre_y || w.surround() != Surround::DarkGray)
            fail("photo_fit");
        w.action(Act::ActualSize)->trigger();
        right_click(centre);
        if (!photo_menu(3) || !w.view().one_to_one) fail("photo_100");
        w.action(Act::Fit)->trigger();
        // A pick: the canvas pass's surround, no undo step. --out: the fitted window with White and Medium Gray.
        const size_t steps = w.history().steps(), position = w.history().position();
        struct Pick {
            Surround s;
            uint32_t rgb;
            const char* name;
            const wchar_t* picture;
        };
        for (const Pick& p : {Pick{Surround::White, 0xFFFFFF, "white", L"-white"},
                              Pick{Surround::MediumGray, 0x777777, "medium", L"-medium"},
                              Pick{Surround::Black, 0x000000, "black", nullptr}}) {
            const auto from = Clock::now();
            w.surround_action(p.s)->trigger();
            if (w.surround() != p.s || !shows(from, p.rgb)) fail(p.name);
            else if (p.s == Surround::White &&   // fix round 1 (I1): saved when picked, before any close
                     scratch_text().find(R"("surround_dark_gray":"white")") == std::string::npos)
                fail("saved_at_once");
            else if (p.picture && !o.out.empty() &&
                     !window_image(w, w.devicePixelRatioF(), &*shot).save(beside(p.picture)))
                fail("png");
        }
        if (w.history().steps() != steps || w.history().position() != position) fail("undo");
        // Each theme keeps its own.
        auto from = Clock::now();
        w.action(Act::ThemeLightGray)->trigger();
        if (w.surround() != Surround::LightGray || !shows(from, theme::kLightGray.panel)) fail("light");
        from = Clock::now();
        w.action(Act::ThemeDarkGray)->trigger();
        if (w.surround() != Surround::Black || !shows(from, 0x000000)) fail("dark");
        // F27: the theme not shown is restored as main restores it from app.json; the close saves it unchanged.
        w.set_surround(ThemeName::LightGray, Surround::White);
        if (w.surround() != Surround::Black || w.surround(ThemeName::LightGray) != Surround::White) fail("restore");
    }

    // cursor_fit, cursor_off: hovers on and off the fitted image.
    send(c, hover(c, P));
    const std::optional<ImagePoint> pressed = at(P);
    const auto magnifier_ok = [](double r) {   // its size and its hot spot at pixel ratio r
        const QCursor m = style::zoom_cursor(r);
        const QImage img = m.pixmap().toImage().convertToFormat(QImage::Format_ARGB32);
        int x0 = img.width(), y0 = img.height(), x1 = -1, y1 = -1;
        for (int y = 0; y < img.height(); ++y)
            for (int x = 0; x < img.width(); ++x)
                if (qAlpha(img.pixel(x, y)) > 0)
                    x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
        const int hx = qRound(m.hotSpot().x() * r), hy = qRound(m.hotSpot().y() * r);   // as qwindowscursor.cpp
        const auto ink = [&](int x, int y) {
            const QRgb p = img.pixel(x, y);
            return qAlpha(p) / 255.0 * (1 - qGray(p) / 255.0);
        };
        const int k = int(3 * r), off = int(std::lround(1.5 * r));   // inside the lens, past the other bar
        double sx = 0, wx = 0, sy = 0, wy = 0;
        for (int i = -k; i <= k; ++i) {
            const double a = ink(hx + i, hy + off), b = ink(hx + off, hy + i);
            sx += a * (hx + i + 0.5), wx += a;
            sy += b * (hy + i + 0.5), wy += b;
        }
        return x1 - x0 + 1 <= 21 * r && y1 - y0 + 1 <= 21 * r && wx > 0 && wy > 0 &&
               std::abs(sx / wx - (hx + 0.5)) <= 0.1 && std::abs(sy / wy - (hy + 0.5)) <= 0.1;
    };
    const bool cursor_fit = pressed && c->cursor_kind() == CanvasCursor::ZoomIn &&
                            c->cursor().shape() == Qt::BitmapCursor && c->windowHandle() &&
                            c->windowHandle()->cursor().shape() == Qt::BitmapCursor &&
                            c->cursor().pixmap().deviceIndependentSize() ==
                                QSizeF(theme::kCursorSize, theme::kCursorSize) &&
                            magnifier_ok(1.0) && magnifier_ok(1.25) && magnifier_ok(1.5) && magnifier_ok(2.0);
    const QPointF L(2, c->height() / 2.0);
    std::string cursor_off = "n/a";
    if (!at(L)) {
        send(c, hover(c, L));
        const bool arrow = c->cursor_kind() == CanvasCursor::Arrow && c->cursor().shape() == Qt::ArrowCursor;
        cursor_off = arrow ? "ok" : "WRONG";
    }

    // click_in: 100 % with the pressed image point still under the pressed point q (P, or nearer the canvas centre
    // where anchoring at P would be clamped).
    const QPointF middle(c->width() / 2.0, c->height() / 2.0);
    QPointF q_in = P;
    for (int i = 0; i < 8 && !(unclamped(at(q_in), q_in, true) && unclamped(at(q_in), q_in, false)); ++i)
        q_in = (q_in + middle) / 2;
    const std::optional<ImagePoint> clicked = at(q_in);
    auto t = Clock::now();
    click(q_in);
    bool click_in = clicked && unclamped(clicked, q_in, true) && unclamped(clicked, q_in, false) && view_after(t) &&
                    centred(anchored(clicked, q_in)) && c->cursor_kind() == CanvasCursor::OpenHand;
    if (click_in) {
        const std::optional<ImagePoint> under = at(q_in);   // at 100 % now
        click_in = under && close_to(under->x, clicked->x) && close_to(under->y, clicked->y);
    }
    std::string window;
    if (!o.out.empty()) {   // P8-R11: the 100 % window picture
        std::optional<NavImage> picture;
        wait_zoom_text_gone(w);   // the 100 % click named its zoom
        w.capture_canvas([&picture](const NavImage& n) { picture = n; });
        const bool saved =
            pump_until([&] { return picture.has_value(); }, std::min(deadline, Clock::now() + kWait)) &&
            window_image(w, w.devicePixelRatioF(), &*picture).save(QString::fromStdWString(o.out.wstring()));
        window = saved ? " window=saved" : " window=WRONG";
    }

    // drag: past the threshold the view pans by the whole offset since the press; a lost let-go ends at a deactivation.
    const QPointF beyond = P + QPointF(d + 10, 0), short_of = P + QPointF(d - 1, 0);
    double cx = w.view().centre_x;
    const double cy = w.view().centre_y;
    t = Clock::now();
    press(P);
    move(beyond);
    const bool held = c->dragging() && c->cursor_kind() == CanvasCursor::ClosedHand;
    release(beyond);
    bool drag = held && view_after(t) && w.view().one_to_one && close_to(w.view().centre_x, cx - (d + 10) * dpr) &&
                close_to(w.view().centre_y, cy) && !c->dragging() && c->cursor_kind() == CanvasCursor::OpenHand;
    cx = w.view().centre_x;
    t = Clock::now();
    press(P);
    move(beyond);
    const bool panning = c->dragging();
    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(&w, &deactivate);
    drag = drag && panning && view_after(t) && !c->dragging() && w.view().one_to_one &&
           close_to(w.view().centre_x, cx - (d + 10) * dpr) && c->cursor_kind() == CanvasCursor::OpenHand;

    // jitter: a move short of the threshold is still a click, both ways.
    t = Clock::now();
    press(P);
    move(short_of);
    release(short_of);
    bool jitter = view_after(t) && !w.view().one_to_one;
    t = Clock::now();
    press(P);
    move(short_of);
    release(short_of);
    jitter = jitter && view_after(t) && w.view().one_to_one;

    // fit_drag: fitted, a drag does nothing.
    t = Clock::now();
    w.action(Act::Fit)->trigger();
    bool fit_drag = view_after(t) && !w.view().one_to_one;
    t = Clock::now();
    press(P);
    move(beyond);
    release(beyond);
    settle(300);
    fit_drag = fit_drag && !w.view().one_to_one && last_view < t;

    // edge: the image point (10, 10) clicked; 100 % anchored there is clamped on both axes.
    const display::CanvasView fv = display::fit_view(iw, ih, s.width(), s.height(), inset);
    const QPointF E((10 - fv.ox) / fv.scale / dpr, (10 - fv.oy) / fv.scale / dpr);
    const std::optional<ImagePoint> edge_point = at(E);
    const ViewState clamped = anchored(edge_point, E);
    t = Clock::now();
    click(E);
    const bool edge = edge_point && view_after(t) && centred(clamped) && !unclamped(edge_point, E, true) &&
                      !unclamped(edge_point, E, false);

    // keys: the View menu's Fit and 100%, the Navigator, then a click on the canvas; buttons: the header shows which.
    const auto button = [&](Act a) -> QToolButton* {
        for (QToolButton* b : w.findChildren<QToolButton*>())
            if (b->defaultAction() == w.action(a)) return b;
        return nullptr;
    };
    QToolButton *const fit_button = button(Act::Fit), *const one_button = button(Act::ActualSize);
    const auto lit = [&](bool one_to_one) {   // the current view's button in text, the other in secondaryText
        if (!fit_button || !one_button) return false;
        const auto ink = [](QToolButton* b) { return b->palette().color(QPalette::ButtonText); };
        const QColor on = style::colour(style::ui().text), off = style::colour(style::ui().secondary_text);
        return ink(one_to_one ? one_button : fit_button) == on && ink(one_to_one ? fit_button : one_button) == off;
    };
    t = Clock::now();
    w.action(Act::Fit)->trigger();
    bool keys = view_after(t) && !w.view().one_to_one;
    bool buttons = lit(false);
    t = Clock::now();
    w.action(Act::ActualSize)->trigger();
    keys = keys && view_after(t) && w.view().one_to_one && c->cursor_kind() == CanvasCursor::OpenHand;
    buttons = buttons && lit(true);
    t = Clock::now();
    w.action(Act::Fit)->trigger();
    keys = keys && view_after(t) && !w.view().one_to_one &&
           c->cursor_kind() == (over_last() ? CanvasCursor::ZoomIn : CanvasCursor::Arrow);
    buttons = buttons && lit(false);
    Navigator* nav = w.navigator();
    t = Clock::now();
    send(nav, mouse(nav, QEvent::MouseButtonPress, nav->point_at(0.5, 0.5)));
    send(nav, mouse(nav, QEvent::MouseButtonRelease, nav->point_at(0.5, 0.5)));
    keys = keys && view_after(t) && w.view().one_to_one && c->cursor_kind() == CanvasCursor::OpenHand;
    buttons = buttons && lit(true);
    t = Clock::now();
    click(P);
    keys = keys && view_after(t) && !w.view().one_to_one;
    buttons = buttons && lit(false);

    // lost_move: a press whose let-go went elsewhere ends at a move with the button up; the next click is a click.
    t = Clock::now();
    w.action(Act::ActualSize)->trigger();
    bool lost_move = view_after(t) && w.view().one_to_one;
    cx = w.view().centre_x;
    press(P);
    send(c, hover(c, beyond));
    lost_move = lost_move && !c->dragging() && w.view().centre_x == cx;
    t = Clock::now();
    click(P);
    lost_move = lost_move && view_after(t) && !w.view().one_to_one;

    // hide: a press ended by a hide event (the canvas stays shown) makes no click at its let-go.
    press(P);
    QHideEvent hidden;
    QCoreApplication::sendEvent(c, &hidden);
    release(P);
    const bool hide = !w.view().one_to_one && c->isVisible();

    // undo: none of the above is a step.
    const bool undo = w.history().steps() == steps0 && w.history_list()->rows() == rows0;

    // level300 (P8-R28, owner feedback 13-9): fitted, the Navigator header's 300% pressed; the click zoom follows the
    // last level chosen. nearest: the 300 % canvas magnifies by nearest neighbour.
    std::string level300 = "ok", nearest = "WRONG(no picture)";
    {
        const auto lfail = [&level300](const std::string& why) {
            if (level300 == "ok") level300 = "WRONG(" + why + ")";
        };
        QToolButton* const zoom_button = button(Act::Zoom300);
        const auto press_button = [&](QToolButton* b) {
            if (!b) return;
            send(b, mouse(b, QEvent::MouseButtonPress, QRectF(b->rect()).center()));
            send(b, mouse(b, QEvent::MouseButtonRelease, QRectF(b->rect()).center()));
        };
        const auto lit_one = [&](QToolButton* current) {   // that button in text, the other two in secondaryText
            const QColor on = style::colour(style::ui().text), off = style::colour(style::ui().secondary_text);
            for (QToolButton* b : {fit_button, one_button, zoom_button})
                if (!b || b->palette().color(QPalette::ButtonText) != (b == current ? on : off)) return false;
            return true;
        };
        const auto around = [&](int zoom, double x, double y) {   // `zoom` around image point (x, y), clamped
            ViewState v;
            v.zoom = zoom;
            return centre_on(v, x, y, iw, ih, s.width(), s.height());
        };
        const auto at_zoom = [&](const ViewState& want) { return centred(want) && w.view().zoom == want.zoom; };
        const size_t steps = w.history().steps(), position = w.history().position();
        // Each zoom step: its own check, then no history step and no position change after it ("<step>_undo").
        const auto judge = [&](const char* step, bool ok) {
            if (!ok) lfail(step);
            else if (w.history().steps() != steps || w.history().position() != position)
                lfail(std::string(step) + "_undo");
        };
        if (w.view().one_to_one || !zoom_button) lfail("start");
        t = Clock::now();
        press_button(zoom_button);
        judge("button", view_after(t) && at_zoom(around(3, iw / 2.0, ih / 2.0)) && w.click_zoom() == 3 &&
                            lit_one(zoom_button) && c->cursor_kind() == CanvasCursor::OpenHand);
        // nearest: in the 60 x 60 device px at the canvas's centre (the photo's), the share of pixels equal to their
        // left or right neighbour (3 in a row at 300 %; bilinear blends them on a textured photo).
        std::optional<NavImage> big;
        wait_zoom_text_gone(w);   // "300%" at the middle would be in the 60 x 60 px
        w.capture_canvas([&big](const NavImage& n) { big = n; });
        if (pump_until([&] { return big.has_value(); }, std::min(deadline, Clock::now() + kWait)) &&
            big->width == s.width() && big->height == s.height()) {
            int same = 0;
            for (int y = big->height / 2 - 30; y < big->height / 2 + 30; ++y)
                for (int x = big->width / 2 - 30; x < big->width / 2 + 30; ++x) {
                    const uint32_t* row = &big->bgra[size_t(y) * size_t(big->width)];
                    same += row[x] == row[x - 1] || row[x] == row[x + 1];
                }
            const double share = same / 3600.0;
            char text[32];
            std::snprintf(text, sizeof text, "%.3f%s", share, share >= 0.95 ? "" : "(WRONG)");
            nearest = text;
            if (!o.out.empty() && !window_image(w, w.devicePixelRatioF(), &*big).save(beside(L"-300"))) lfail("png");
        }
        t = Clock::now();
        click(P);   // 300 %: fitted
        judge("click_fit", view_after(t) && !w.view().one_to_one && lit_one(fit_button));
        const std::optional<ImagePoint> pressed3 = at(P);
        t = Clock::now();
        click(P);   // fitted: the last level chosen, the pressed point under the mouse
        judge("click_300",
              pressed3 && view_after(t) && w.view().one_to_one && w.view().zoom == 3 && lit_one(zoom_button));
        const std::optional<ImagePoint> under = at(P);
        judge("anchor", pressed3 && under &&
                            std::hypot(under->x - pressed3->x, under->y - pressed3->y) * 3 <= 1);   // 1 device px
        const double cx3 = w.view().centre_x, cy3 = w.view().centre_y;
        t = Clock::now();
        press(P);
        move(P + QPointF(30 / dpr, 0));   // 30 device px past the threshold: 10 image px at 300 %
        release(P + QPointF(30 / dpr, 0));
        judge("drag", view_after(t) && w.view().zoom == 3 && close_to(w.view().centre_x, cx3 - 10) &&
                          close_to(w.view().centre_y, cy3) && c->cursor_kind() == CanvasCursor::OpenHand);
        t = Clock::now();
        send(nav, mouse(nav, QEvent::MouseButtonPress, nav->point_at(0.45, 0.6)));
        send(nav, mouse(nav, QEvent::MouseButtonRelease, nav->point_at(0.45, 0.6)));
        judge("navigator", view_after(t) && at_zoom(around(3, 0.45 * iw, 0.6 * ih)) && lit_one(zoom_button));
        const ViewState before = w.view();
        t = Clock::now();
        press_button(one_button);   // 100 % around the same centre
        judge("100", view_after(t) && at_zoom(around(1, before.centre_x, before.centre_y)) && w.click_zoom() == 1 &&
                         lit_one(one_button));
        t = Clock::now();
        w.action(Act::Fit)->trigger();
        const bool fitted = view_after(t) && !w.view().one_to_one;
        t = Clock::now();
        click(P);
        judge("click_100", fitted && view_after(t) && w.view().one_to_one && w.view().zoom == 1);
        // main's restore (set_click_zoom, from app.json): fitted with the view's zoom 1, a click goes to 300 %.
        w.action(Act::Fit)->trigger();
        w.set_click_zoom(3);
        t = Clock::now();
        click(P);
        judge("restore", view_after(t) && w.view().one_to_one && w.view().zoom == 3);
        w.action(Act::ActualSize)->trigger();   // the click zoom 100 % again for the parts after
        w.action(Act::Fit)->trigger();
    }

    // levels (spec item 154): the header's arrow holds the zoom menu; each of its entries is that view, checked, and no step; the third button is the
    // last zoom beside 100 %; Fill has no letterbox, a click there is the last zoom and the next click Fill again.
    std::string levels = "ok";
    {
        const auto fail_level = [&levels](const std::string& why) {
            if (levels == "ok") levels = "WRONG(" + why + ")";
        };
        const auto& entries = w.zoom_actions();
        const auto choose = [&](size_t i) {
            t = Clock::now();
            entries[i]->trigger();
            return view_after(t) && entries[i]->isChecked();
        };
        QToolButton* arrow = nullptr;
        for (QToolButton* b : w.left_panel()->findChildren<QToolButton*>())
            if (b->menu() && b->menu()->actions().contains(entries[0])) arrow = b;
        if (!arrow || !arrow->isVisible() || arrow->menu()->actions().size() != 15) fail_level("arrow");
        const size_t steps = w.history().steps();
        for (size_t i = 0; i < std::size(kZoomLevels); ++i) {
            const ZoomLevel& l = kZoomLevels[i];
            const QString text = QString::number(l.percent) + QStringLiteral("%");
            if (!choose(i + 2) || entries[i + 2]->text() != text || !w.view().one_to_one || w.view().fill || w.view().zoom != l.zoom ||
                w.click_zoom() != l.zoom || w.zoom_text() != text.toStdWString() || (l.zoom != 1 && w.action(Act::Zoom300)->text() != text))
                fail_level(std::to_string(l.percent));
        }
        const auto covers = [&] {
            const ViewState& v = w.view();
            return v.one_to_one && v.fill && image_at(v, 0, 0, iw, ih, s.width(), s.height()) &&
                   image_at(v, s.width() - 1, s.height() - 1, iw, ih, s.width(), s.height()) &&
                   std::abs(std::min(iw * v.zoom - s.width(), ih * v.zoom - s.height())) <= 1e-6;
        };
        const auto shot = [&](const wchar_t* name) {
            if (o.out.empty()) return;
            std::optional<NavImage> n;
            wait_zoom_text_gone(w);
            w.capture_canvas([&n](const NavImage& got) { n = got; });
            if (!pump_until([&] { return n.has_value(); }, std::min(deadline, Clock::now() + kWait)) ||
                !window_image(w, w.devicePixelRatioF(), &*n).save(beside(name)))
                fail_level("png");
        };
        if (!choose(2)) fail_level("6_again");
        shot(L"-6");
        if (!choose(1) || !covers() || w.click_zoom() != 1.0 / 16) fail_level("fill");
        shot(L"-fill");
        if (!choose(4)) fail_level("25");
        if (!choose(1)) fail_level("fill_again");
        t = Clock::now();
        click(P);
        if (!view_after(t) || w.view().fill || w.view().zoom != 0.25) fail_level("click_from_fill");
        t = Clock::now();
        click(P);
        if (!view_after(t) || !covers()) fail_level("click_to_fill");
        if (w.history().steps() != steps) fail_level("undo");
        if (!choose(0) || w.view().one_to_one) fail_level("fit");
        w.action(Act::ActualSize)->trigger();   // the click zoom 100 % again for the parts after
        w.action(Act::Fit)->trigger();
    }

    // preview: a click while only the embedded JPEG is shown zooms by the RAW's size; its Load keeps the view.
    // A photo held decoded shows no Preview (plan 22d, F3), so a copy the loader does not hold is opened.
    namespace fs = std::filesystem;
    const fs::path copy = fs::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-zoom-copy.ARW";
    fs::copy_file(o.photo, copy, fs::copy_options::overwrite_existing);
    w.open_photo(copy);
    const uint64_t g2 = w.generation();
    bool preview = pump_until([&] { return preview_of == g2 || load_of == g2 || !error.empty(); }, deadline) &&
                   preview_of == g2 && load_of != g2 && !w.view().one_to_one;
    if (preview) {
        const std::optional<ImagePoint> p2 = at(P);
        t = Clock::now();
        click(P);
        preview = p2 && view_after(t) && centred(anchored(p2, P));
        const ViewState kept = w.view();
        preview = preview && pump_until([&] { return load_of == g2 || !error.empty(); }, deadline) && load_of == g2 &&
                  w.view().one_to_one && w.view().centre_x == kept.centre_x && w.view().centre_y == kept.centre_y;
    }

    // carry (spec item 154): at 100 % the next photo opens at the same zoom and place.
    if (!w.view().one_to_one) w.action(Act::ActualSize)->trigger();
    bool reopen = w.view().one_to_one;
    {
        const ViewState kept = w.view();
        w.open_photo(copy);
        const uint64_t g = w.generation();
        reopen = reopen && pump_until([&] { return load_of == g || !error.empty(); }, deadline) && load_of == g && w.view().one_to_one &&
                 w.view().zoom == kept.zoom && close_to(w.view().centre_x, kept.centre_x) && close_to(w.view().centre_y, kept.centre_y);
        if (!reopen) fail("carry");
    }
    // reopen: fitted, the cursor follows the last mouse position once the size is known.
    w.action(Act::Fit)->trigger();
    w.open_photo(copy);
    const uint64_t g3 = w.generation();
    reopen = reopen && !w.view().one_to_one;
    // early: the size is known first (on_size), the photo's first picture comes tens of ms later.
    const auto framed = [&](uint64_t g) { return preview_of == g || load_of == g || !error.empty(); };
    bool early = pump_until([&] { return w.photo_size().width() > 0 || framed(g3); }, deadline) &&
                 w.photo_size().width() > 0 && !framed(g3) && over_last();
    if (early) {
        early = c->cursor_kind() == CanvasCursor::Arrow;
        click(P);
        early = early && !w.view().one_to_one;
        const size_t menus = popups.size();
        right_click(q);   // surround: nor a right click off the photo (P8-R19, as the click)
        if (popups.size() != menus) fail("early");
    }
    reopen = reopen && pump_until([&] { return framed(g3); }, deadline) && error.empty() &&
             c->cursor_kind() == (over_last() ? CanvasCursor::ZoomIn : CanvasCursor::Arrow);
    pump_until([&] { return load_of == g3 || !error.empty(); }, deadline);   // the decode done before the next open

    // load_fail: at 100 % on a photo whose decode then fails, the failed load leaves it fitted. The copy is cut at 99 %
    // of its length (its header and preview read). Its decode fails within tens of ms of the open, so it is held (the
    // loader's decode hook) until its size is known (on_size) and 100 % is taken with the View menu's 100%.
    const fs::path cut = fs::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-zoom-cut.ARW";
    {
        std::ifstream in(o.photo, std::ios::binary);
        const std::vector<char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::ofstream(cut, std::ios::binary).write(bytes.data(), std::streamsize(bytes.size() / 100 * 99));
    }
    error.clear();
    std::atomic<bool> hold{true};
    w.loader()->decode_hook_for_test = [&hold, deadline] {
        while (hold && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    w.open_photo(cut);
    const uint64_t g4 = w.generation();
    std::string load_fail = "WRONG(no size)";
    if (pump_until([&] { return w.photo_size().width() > 0 || !error.empty(); }, deadline) &&
        w.photo_size().width() > 0 && error.empty()) {
        w.action(Act::ActualSize)->trigger();
        const bool zoomed = w.view().one_to_one;
        hold = false;
        pump_until([&] { return load_of == g4 || !error.empty(); }, deadline);
        load_fail = error.empty() ? "n/a"
                    : zoomed && !w.view().one_to_one && c->cursor_kind() == CanvasCursor::Arrow && w.photo().empty()
                        ? "ok"
                        : "WRONG";
    }

    hold = false;
    w.loader()->decode_hook_for_test = nullptr;
    const size_t ignored = guard.ignored();
    w.close();
    std::error_code ec;
    fs::remove(cut, ec);   // this run's own files
    fs::remove(copy, ec);
    {   // surround: the close kept each theme's choice; the user's app.json untouched
        const std::string saved = scratch_text();
        fs::remove(scratch, ec);
        if (saved.find(R"("surround_dark_gray":"black")") == std::string::npos ||
            saved.find(R"("surround_light_gray":"white")") == std::string::npos)
            fail("saved");
        if (config_stamp() != stamp_before) fail("config");
    }
    const auto mark = [](bool ok) { return ok ? "ok" : "WRONG"; };
    const auto name = o.photo.filename().u8string();
    char line[1024];
    std::snprintf(line, sizeof line,
                  "selftest-zoom: photo=%s dpr=%.2f threshold=%d%s cursor_fit=%s cursor_off=%s click_in=%s drag=%s "
                  "jitter=%s fit_drag=%s edge=%s keys=%s buttons=%s lost_move=%s hide=%s level300=%s nearest=%s levels=%s "
                  "preview=%s reopen=%s early=%s undo=%s load_fail=%s theme_canvas=%s surround=%s rgb=%s ignored=%zu%s",
                  std::string(name.begin(), name.end()).c_str(), dpr, d,
                  windows_threshold ? "" : "(WRONG: not Windows' drag threshold)", mark(cursor_fit), cursor_off.c_str(),
                  mark(click_in), mark(drag), mark(jitter), mark(fit_drag), mark(edge), mark(keys), mark(buttons),
                  mark(lost_move), mark(hide), level300.c_str(), nearest.c_str(), levels.c_str(), mark(preview), mark(reopen),
                  mark(early), mark(undo), load_fail.c_str(), theme_canvas.c_str(), surround.c_str(), rgb.c_str(), ignored,
                  window.c_str());
    print_line(line, o.report);
    return cursor_fit && cursor_off != "WRONG" && click_in && drag && jitter && fit_drag && edge && keys && buttons &&
                   lost_move && hide && level300 == "ok" && levels == "ok" && nearest.find("WRONG") == std::string::npos && preview &&
                   reopen && early && undo &&
                   (load_fail == "ok" || load_fail == "n/a") && windows_threshold && theme_canvas == "ok" &&
                   surround == "ok" && rgb.starts_with("ok") && window != " window=WRONG"
               ? 0
               : 1;
}

}  // namespace otaru::app
