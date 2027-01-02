#include <QMenu>
#include <QCoreApplication>
#include <QImage>
#include <QDropEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/compare_view.hpp"
#include "app/edits.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

// Some pixels of the picture differ clearly from each other (a photo, not a flat fill)
bool has_picture(const QImage& img) {
    if (img.isNull() || std::max(img.width(), img.height()) < CompareView::kMinLongSide) return false;
    int lo = 255, hi = 0;
    for (int y = 0; y < img.height(); y += 4)
        for (int x = 0; x < img.width(); x += 4) {
            const int l = qGray(img.pixel(x, y));
            lo = std::min(lo, l);
            hi = std::max(hi, l);
        }
    return hi - lo > 40;
}

}  // namespace

// --selftest-compare <CC0 folder> --data-dir <d> [--pictures <dir>] (plan 15b task 3, P15b-R2): the Library's view icons and the two-photo Compare view on
// the real window with Qt events. Three CC0 photos are imported into the test catalog <d>; <stem>-app.json is the window's scratch app.json. Checks:
// - icons: a press on each icon changes the mode (Grid, Loupe, Compare, Grid), the current mode's icon is drawn in kAccent and the others are not, the
//   icons are hidden in Develop and back in Library, and they leave the info line's sentence its room (Loupe, a photo open);
// - empty_reference: the photo is on the right, the left shows the words and no picture;
// - strip_drag: a press and a drag on a strip cell reaches the drag and leaves the current photo; without the drag the release picks it;
// - pair: a strip photo dropped on the left side: both get a picture (a photo's pixels, at least kMinLongSide); the key C and the View > Compare action
//   reach it; the right side takes no strip photo;
// - arrows: Right moves the right side to the next photo (its picture changes), Left back, at the end nothing; the reference stays, as through the Loupe;
// - file_reference: a PNG from outside dropped on the left: in the catalog, the reference, the current photo the same;
// - wipe_*: Image Wipe on the same two: A alone left of the line, a drag past the window's edge and back, the four kinds (pictures beside the exe), off again;
// - film_wipe_*: "Without Film" on one photo brings the icons: its film left of the line, without film right; an edit changes both; `\` let go keeps it;
// - edits: a film chosen on the photo in the loupe is in its Compare picture afterwards (the old request's picture is replaced);
// - mode_is_not_history: Ctrl+Z in Compare does not change the mode or the photo's History;
// - click: a press changes nothing, a double click on the right shows its photo in the loupe;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; the CC0 folder the same.
// --pictures <dir>: instead of testing, the three window pictures (grid, loupe, compare) of this --lang and --theme.
// Exit 0 when every check passes, else 1.
int selftest_compare(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-compare: usage error: --selftest-compare <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-compare: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-compare: data-dir refused: " + why, o.report);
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
    std::string line = "selftest-compare:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [](const std::wstring&) {};
        if (!catalog.empty() && !n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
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
        const bool ok = w->closed() && (!w->catalog() || true);
        guard.reset();
        w.reset();
        return ok;
    };
    const auto first_frame = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(40));
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(40);
    };
    const auto mouse_on = [&](QWidget* wd, QPoint p, QEvent::Type type) {
        QMouseEvent e(type, QPointF(p), wd->mapToGlobal(QPointF(p)), Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(wd, &e);
    };
    const auto click_on = [&](QWidget* wd, QPoint p) {
        mouse_on(wd, p, QEvent::MouseButtonPress);
        mouse_on(wd, p, QEvent::MouseButtonRelease);
        settle(60);
    };
    const auto pictures_of = [&](bool left, bool right, int secs = 90) {
        return pump_until(
            [&] {
                return (!left || has_picture(w->compare_view()->side(0).picture)) &&
                       (!right || has_picture(w->compare_view()->side(1).picture));
            },
            Clock::now() + std::chrono::seconds(secs));
    };
    const auto picked = [&](std::initializer_list<size_t> indices) {   // the strip's selection: the first plain, the others Ctrl
        bool first = true;
        for (const size_t i : indices) {
            click_cell_of(w->filmstrip(), i, first ? Qt::NoModifier : Qt::ControlModifier);
            first = false;
        }
        settle(60);
    };

    // ---- a new catalog with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-compare: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    const double dpr = w->devicePixelRatioF();
    if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa, pb, pc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }

    // --pictures: see the end of this block
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString(
                (o.pictures / (L"2026-11-30_window_library-" + widen(std::string(what) + "-" + tag) + L"_plan15b-task3.png")).wstring());
        };
        bool ok = true;
        const auto save = [&](const char* what, const NavImage* canvas) {
            settle(300);
            const bool saved = window_image(*w, dpr, canvas).save(name(what));
            if (!saved) print_line(std::string("selftest-compare: picture ") + what + " not saved", o.report);
            ok = ok && saved;
        };
        picked({1});
        w->set_reference(w->source().photos[0]);
        w->set_mode(Mode::Grid);
        save("grid", nullptr);
        w->set_mode(Mode::Loupe);
        loaded();
        {
            wait_zoom_text_gone(*w);
            std::optional<NavImage> canvas;
            w->capture_canvas([&canvas](const NavImage& image) { canvas = image; });
            ok = ok && pump_until([&] { return canvas.has_value(); }, Clock::now() + std::chrono::seconds(10));
            save("loupe", canvas ? &*canvas : nullptr);
        }
        w->set_mode(Mode::Compare);
        ok = ok && pictures_of(true, true);
        save("compare", nullptr);
        close();
        tidy();
        print_line(std::string("selftest-compare: pictures ") + (ok ? "PASS" : "FAIL"), o.report);
        return ok ? 0 : 1;
    }

    // ---- icons
    {
        w->set_mode(Mode::Grid);
        ViewIcons* icons = w->view_icons();
        const auto press_icon = [&](ViewIcons::Kind k) { click_on(icons, icons->button(k).center()); };
        press_icon(ViewIcons::Loupe);
        const bool to_loupe = w->mode() == Mode::Loupe;
        press_icon(ViewIcons::Compare);
        const bool to_compare = w->mode() == Mode::Compare;
        press_icon(ViewIcons::Grid);
        const bool to_grid = w->mode() == Mode::Grid;
        check("icons_click", to_loupe && to_compare && to_grid && icons->isVisible());
        // the current mode's icon is drawn in kAccent, the others in no accent
        const auto accent_in = [&](ViewIcons::Kind k) {
            const QImage img = icons->grab().toImage();
            const QRect r = icons->button(k);
            const double s = double(img.width()) / icons->width();
            const QRgb want = style::colour(theme::kAccent).rgb();
            int n = 0;
            for (int y = int(r.top() * s); y < int((r.bottom() + 1) * s); ++y)
                for (int x = int(r.left() * s); x < int((r.right() + 1) * s); ++x) {
                    const QRgb c = img.pixel(x, y);
                    n += std::abs(qRed(c) - qRed(want)) < 12 && std::abs(qGreen(c) - qGreen(want)) < 12 && std::abs(qBlue(c) - qBlue(want)) < 12;
                }
            return n;
        };
        w->set_mode(Mode::Loupe);
        const bool accent_loupe = accent_in(ViewIcons::Loupe) > 20 && accent_in(ViewIcons::Grid) == 0 && accent_in(ViewIcons::Compare) == 0;
        w->set_mode(Mode::Compare);
        const bool accent_compare = accent_in(ViewIcons::Compare) > 20 && accent_in(ViewIcons::Grid) == 0 && accent_in(ViewIcons::Loupe) == 0;
        w->set_mode(Mode::Grid);
        const bool accent_grid = accent_in(ViewIcons::Grid) > 20 && accent_in(ViewIcons::Loupe) == 0;
        check("icons_accent", accent_loupe && accent_compare && accent_grid);
        {   // owner 2026-12-25: the icons work in Develop too, its right panel stays, and Ctrl+Z is the open photo's own there
            w->set_mode(Mode::Develop);
            loaded();
            const bool shown = !icons->isHidden() && accent_in(ViewIcons::Loupe) > 20;
            press_icon(ViewIcons::Grid);
            const bool grid = w->mode() == Mode::Grid && w->in_develop() && w->right_panel()->isVisible() && w->grid()->isVisible() && w->canvas()->isHidden();
            settle(200);
            window_image(*w, w->devicePixelRatioF()).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-develop-grid.png"));
            const RenderSettings before = w->settings();
            w->action(Act::RotateRight)->trigger();   // in Develop: a step of the open photo, not a library step
            const bool own = w->settings() != before && w->action(Act::Undo)->isEnabled();
            w->action(Act::Undo)->trigger();
            const bool undone = w->settings() == before;
            press_icon(ViewIcons::Compare);
            const bool compare = w->mode() == Mode::Compare && w->in_develop() && w->right_panel()->isVisible();
            press_icon(ViewIcons::Loupe);
            const bool single = w->mode() == Mode::Develop && w->canvas()->isVisible();
            check("icons_develop", shown && grid && own && undone && compare && single,
                  std::format("shown={} grid={} own={} undone={} compare={} single={}", shown, grid, own, undone, compare, single));
        }
        {   // the background colour menu: on the grid's empty ground, on Compare, and in a cell's menu; the colour is the ground behind both
            std::vector<QMenu*> popups;
            w->popup_menu = [&](QMenu& m, QPoint) { popups.push_back(&m); };
            const auto right = [&](QWidget* to, QPointF at) {
                QMouseEvent e(QEvent::MouseButtonPress, at, to->mapToGlobal(at), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
                QCoreApplication::sendEvent(to, &e);
            };
            const theme::Surround was = w->surround();
            w->set_mode(Mode::Grid);
            settle(100);
            const Box c0 = w->grid()->cell_rect(0);
            right(w->grid(), QPointF(c0.x + c0.w / 2.0, c0.y + c0.h / 2.0));
            const bool cell = popups.size() == 1 && popups[0] != w->surround_menu() && popups[0]->actions().contains(w->surround_menu()->menuAction());
            right(w->grid(), QPointF(3, w->grid()->height() - 3));
            const bool empty = popups.size() == 2 && popups[1] == w->surround_menu();
            bool painted = true;
            for (const theme::Surround s : {theme::Surround::White, theme::Surround::MediumGray, was}) {
                w->surround_action(s)->trigger();
                painted = painted && w->surround() == s;
                for (const Mode m : {Mode::Grid, Mode::Compare}) {
                    w->set_mode(m);
                    settle(50);
                    const QImage img = window_image(*w, w->devicePixelRatioF());
                    img.save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-ground-%1-%2.png").arg(int(s)).arg(m == Mode::Grid ? "grid" : "pair"));
                    QWidget* view = m == Mode::Grid ? static_cast<QWidget*>(w->grid()) : w->compare_view();
                    const QPoint at = view->mapTo(w.get(), QPoint(-4, view->height() - 4)) * w->devicePixelRatioF();   // the margin left of it
                    painted = painted && img.pixel(at) == style::colour(theme::surround_colour(s)).rgb();
                }
            }
            right(w->compare_view(), QPointF(20, 20));
            const bool compare = popups.size() == 3 && popups[2] == w->surround_menu();
            w->popup_menu = nullptr;
            check("ground_menu", cell && empty && compare && painted, std::format("cell={} empty={} compare={} painted={}", cell, empty, compare, painted));
        }
        w->set_mode(Mode::Loupe);
        // the info line's sentence starts right of the icons (a photo is open)
        loaded();
        w->info_line()->set_message({});   // the import notice goes; the photo's sentence is under it
        settle(200);
        const auto drawn = w->info_line()->drawn();
        const int icons_right = icons->geometry().right();
        check("icons_room", !drawn.empty() && drawn.front().x > icons_right, drawn.empty() ? "no sentence: " + narrow(w->info_line()->shown()) : std::format("first={:.0f} icons_right={}", drawn.front().x, icons_right));
        w->set_mode(Mode::Grid);
    }

    // ---- the reference (owner 2027-01-01): left, dropped there; right the current photo
    picked({0, 1});
    picked({1});
    press(Qt::Key_C);   // the key
    check("key_c", w->mode() == Mode::Compare);
    CompareView* const cv = w->compare_view();
    const auto drop_on = [&](int side, const QMimeData& m) {   // the three events Qt sends; true: taken
        const Box b = cv->picture_box(side);
        const QPoint at(b.x + b.w / 2, b.y + b.h / 2);
        QDragEnterEvent in(at, Qt::CopyAction, &m, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(cv, &in);
        settle(50);
        if (side == 0) window_image(*w, dpr).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-drag-over.png"));
        if (!in.isAccepted()) {
            QDragLeaveEvent out;
            QCoreApplication::sendEvent(cv, &out);
            return false;
        }
        QDropEvent e(QPointF(at), Qt::CopyAction, &m, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(cv, &e);
        settle(100);
        return e.isAccepted();
    };
    {
        const bool right = pictures_of(false, true);
        const ComparePair p = w->compare_shown();
        const QImage img = cv->grab().toImage();
        const Box b = cv->picture_box(0);
        const double s = double(img.width()) / cv->width();
        const QRgb bg = img.pixel(int((b.x + 12) * s), int((b.y + 12) * s));
        int ink = 0;
        for (int y = int((b.y + 12) * s); y < int((b.y + b.h - 12) * s); ++y)
            for (int x = int((b.x + 12) * s); x < int((b.x + b.w - 12) * s); ++x) ink += img.pixel(x, y) != bg;
        window_image(*w, dpr).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-empty.png"));
        check("empty_reference", right && p.first == npos && p.second == 1 && !cv->side(0).present && cv->side(0).picture.isNull() && ink > 100,
              std::format("right={} shown={},{} ink={}", right, int64_t(p.first), p.second, ink));
    }
    {
        ThumbStrip* strip = w->filmstrip();
        const Box c = strip->cell_rect(0);
        const QPoint at(c.x + c.w / 2, c.y + c.h / 2);
        const auto real = w->left_down;
        int drags = 0;
        w->left_down = [] { return true; };
        w->drag_seam = [&] { ++drags; };
        mouse_on(strip, at, QEvent::MouseButtonPress);
        mouse_on(strip, at + QPoint(0, -60), QEvent::MouseMove);
        mouse_on(strip, at + QPoint(0, -60), QEvent::MouseButtonRelease);
        settle(60);
        const bool stays = w->current() == 1;
        w->drag_seam = nullptr;
        w->left_down = real;
        picked({0});
        const bool click = w->current() == 0;
        picked({1});
        check("strip_drag", drags == 1 && stays && click && w->current() == 1, std::format("drags={} stays={} click={}", drags, stays, click));
    }
    {
        const std::unique_ptr<QMimeData> m = w->drag_mime(0);
        const bool right_refused = !drop_on(1, *m);
        check("drop", right_refused && drop_on(0, *m) && w->current() == 1, std::format("right_refused={}", right_refused));
    }
    const bool two = pictures_of(true, true);
    const ComparePair shown = w->compare_shown();
    check("pair", two && shown.first == 0 && shown.second == 1 && !cv->side(0).current && cv->side(1).current,
          std::format("pictures={} shown={},{}", two, shown.first, shown.second));
    {
        const QImage l = w->compare_view()->side(0).picture, r = w->compare_view()->side(1).picture;
        check("pictures_differ", two && l != r);
    }
    {   // a film key is a hash, half of them have bit 63: one that no Compare slot waits for must go on to the film thumbnails
        ThumbImage other;
        other.key = (uint64_t(1) << 63) | 0x5A5A5A5Aull;
        check("film_key_passes", !w->compare_thumb_for_test(other));
    }
    w->set_mode(Mode::Grid);
    w->action(Act::Compare)->trigger();
    check("menu_action", w->mode() == Mode::Compare && w->action(Act::Compare)->isChecked() && !w->action(Act::Grid)->isChecked());

    // ---- arrows
    {
        const QImage before = w->compare_view()->side(1).picture;
        press(Qt::Key_Right);
        const bool moved = w->compare_shown().second == 2;
        const bool changed = pump_until([&] { return has_picture(w->compare_view()->side(1).picture) && w->compare_view()->side(1).picture != before; },
                                        Clock::now() + std::chrono::seconds(90));
        press(Qt::Key_Right);   // at the end: nothing
        const bool end = w->compare_shown().second == 2;
        press(Qt::Key_Left);
        const bool back = w->compare_shown().second == 1 && w->compare_shown().first == 0;
        check("arrows", moved && changed && end && back, std::format("moved={} changed={} end={} back={}", moved, changed, end, back));
        pictures_of(true, true);
        w->set_mode(Mode::Loupe);   // the reference outlives the view and a selection
        picked({2});
        w->set_mode(Mode::Compare);
        settle(100);
        check("reference_stays", w->compare_shown().first == 0 && w->compare_shown().second == 2 && pictures_of(true, true));
        picked({1});
        // leaving Compare while a decode runs must not leave the cell blank for good
        press(Qt::Key_Right);
        w->set_mode(Mode::Loupe);
        settle(6000);
        w->set_mode(Mode::Compare);
        check("return_after_leave", pictures_of(false, true));
        picked({0, 1});   // the state the next block expects: photo 0 open, photo 1 picked
        pictures_of(true, true);
    }

    // ---- Image Wipe (owner 2027-01-01): photo 0 is A (open), photo 1 is B
    {
        const auto canvas_now = [&] {
            wait_zoom_text_gone(*w);
            std::optional<NavImage> c;
            w->capture_canvas([&c](const NavImage& image) { c = image; });
            pump_until([&] { return c.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return c.value_or(NavImage{});
        };
        const auto half_same = [](const NavImage& a, const NavImage& b, bool right) {   // the left or the right half but the middle's 8 columns
            if (a.width != b.width || a.height != b.height || a.width < 64) return false;
            for (int y = 0; y < a.height; ++y)
                for (int x = right ? a.width / 2 + 8 : 0; x < (right ? a.width : a.width / 2 - 8); ++x)
                    if (a.bgra[size_t(y) * a.width + x] != b.bgra[size_t(y) * a.width + x]) return false;
            return true;
        };
        w->set_mode(Mode::Loupe);
        loaded();
        settle(1500);
        const NavImage alone = canvas_now();
        w->set_mode(Mode::Compare);   // the key brings the viewer
        press(Qt::CTRL | Qt::Key_W);
        const bool on = w->mode() == Mode::Loupe && w->action(Act::ImageWipe)->isChecked() && !w->wipe_icons()->isHidden() &&
                        pump_until([&] { return w->wipe_showing(); }, Clock::now() + std::chrono::seconds(90));
        settle(800);
        const NavImage half = canvas_now();
        check("wipe_on", on && half_same(alone, half, false) && !half_same(alone, half, true),
              std::format("on={} left={} right={}", on, half_same(alone, half, false), half_same(alone, half, true)));
        // a drag that leaves the window goes on: one way the line wraps and the sides change, the same way back is the same picture
        QWidget* cv = w->canvas();
        const QPoint mid = cv->rect().center();
        const double from = w->wipe()->pos;
        bool changed = false;
        mouse_on(cv, mid, QEvent::MouseButtonPress);
        for (int i = 1; i <= 30; ++i) {
            mouse_on(cv, mid + QPoint(i * cv->width() / 20, 0), QEvent::MouseMove);
            changed = changed || w->wipe()->pos > 1;
        }
        const double away = w->wipe()->pos;
        for (int i = 29; i >= 0; --i) mouse_on(cv, mid + QPoint(i * cv->width() / 20, 0), QEvent::MouseMove);
        mouse_on(cv, mid, QEvent::MouseButtonRelease);
        settle(300);
        check("wipe_drag", changed && std::abs(away - from) > 0.01 && std::abs(w->wipe()->pos - from) < 0.01 && !w->view().one_to_one,
              std::format("from={:.3f} away={:.3f} back={:.3f}", from, away, w->wipe()->pos));
        for (const WipeKind k : {WipeKind::Vertical, WipeKind::Diagonal, WipeKind::Mix}) {
            click_on(w->wipe_icons(), w->wipe_icons()->button(int(k)).center());
            settle(200);
            const NavImage shot = canvas_now();
            window_image(*w, dpr, &shot).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-wipe-%1.png").arg(int(k)));
        }
        {   // an edit of A shows at once, B stays; an eyedropper sees the open photo alone
            click_on(w->wipe_icons(), w->wipe_icons()->button(int(WipeKind::Horizontal)).center());
            RenderSettings s = w->settings();
            s.exposure_ev += 1;
            w->adjustments().set_settings(s);
            w->settings_changed(s, Change{"exposure_ev"});
            settle(2500);
            const NavImage edited = canvas_now();
            w->action(Act::Undo)->trigger();
            settle(2500);
            const NavImage back = canvas_now();
            check("wipe_live", !half_same(half, edited, false) && half_same(half, edited, true) && half_same(half, back, false) && half_same(half, back, true));
            w->action(Act::WbSelector)->trigger();
            settle(300);
            const bool paused = w->wipe() && !w->wipe_showing() && !w->view_marks_shown_wipe();
            w->action(Act::WbSelector)->trigger();
            settle(300);
            check("wipe_eyedropper", paused && w->wipe_showing() && w->view_marks_shown_wipe());
            click_on(w->wipe_icons(), w->wipe_icons()->button(int(WipeKind::Mix)).center());
        }
        check("wipe_icons", w->wipe() && w->wipe()->kind == WipeKind::Mix);
        press(Qt::CTRL | Qt::Key_W);
        settle(500);
        const NavImage after = canvas_now();
        check("wipe_off", !w->wipe() && half_same(alone, after, false) && half_same(alone, after, true));
        press(Qt::CTRL | Qt::Key_W);
        click_cell_of(w->filmstrip(), 2, Qt::ControlModifier);   // three photos: it ends, and cannot be turned on
        settle(100);
        check("wipe_two_only", !w->wipe() && !w->action(Act::ImageWipe)->isEnabled() && w->wipe_icons()->isHidden());

        // one photo, "Without Film": its film against no film
        picked({0});
        settle(1500);
        const auto set = [&](RenderSettings s, const char* control) {
            w->adjustments().set_settings(s);
            w->settings_changed(s, Change{control});
            settle(3000);
        };
        RenderSettings s = w->settings();
        s.film = "kodak_portra_400";
        set(s, "film");
        const auto near_half = [](const NavImage& a, const NavImage& b, bool right) {   // within 2 steps a channel
            if (a.width != b.width || a.height != b.height || a.width < 64) return false;
            for (int y = 0; y < a.height; ++y)
                for (int x = right ? a.width / 2 + 8 : 0; x < (right ? a.width : a.width / 2 - 8); ++x)
                    for (int c = 0; c < 24; c += 8)
                        if (std::abs(int(a.bgra[size_t(y) * a.width + x] >> c & 255) - int(b.bgra[size_t(y) * a.width + x] >> c & 255)) > 2) return false;
            return true;
        };
        const NavImage film = canvas_now();
        const bool hidden = w->wipe_icons()->isHidden() && !w->action(Act::ImageWipe)->isEnabled();
        w->action(Act::WithoutFilm)->trigger();
        settle(800);
        const NavImage none = canvas_now();
        const bool offered = !w->wipe_icons()->isHidden() && w->action(Act::ImageWipe)->isEnabled() && !w->wipe();
        const auto pressed = Clock::now();
        click_on(w->wipe_icons(), w->wipe_icons()->button(int(WipeKind::Horizontal)).center());
        const auto wiped = [&]() -> std::optional<FrameTimes> {   // the first frame with the line after the press
            for (const FrameTimes& f : w->renderer()->frames())
                if (f.wipe && f.presented > pressed) return f;
            return std::nullopt;
        };
        const bool shows = pump_until([&] { return wiped().has_value(); }, Clock::now() + std::chrono::seconds(10));
        const double took = shows ? std::chrono::duration<double, std::milli>(wiped()->presented - pressed).count() : -1;
        settle(800);
        const NavImage both = canvas_now();
        window_image(*w, dpr, &both).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-wipe-film.png"));
        line += std::format(" film_wipe_ms={:.0f}", took);
        check("film_wipe_on", took < 500 && hidden && offered && shows && !near_half(film, none, false) && !near_half(film, none, true) &&
                                  half_same(film, both, false) && near_half(none, both, true),
              std::format("hidden={} offered={} shows={} left={} right={}", hidden, offered, shows, half_same(film, both, false), near_half(none, both, true)));
        {
            QKeyEvent up(QEvent::KeyRelease, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(w->canvas(), &up);
            check("film_wipe_stays", w->wipe_showing());
        }
        s = w->settings();
        s.exposure_ev += 1;
        set(s, "exposure_ev");
        const NavImage edited = canvas_now();
        w->action(Act::Undo)->trigger();
        settle(3000);
        const NavImage back = canvas_now();
        check("film_wipe_live", !near_half(both, edited, false) && !near_half(both, edited, true) && near_half(both, back, false) && near_half(both, back, true));
        press(Qt::CTRL | Qt::Key_W);   // the wipe alone: the photo without film again
        settle(800);
        const NavImage none_again = canvas_now();
        const bool left_on = !w->wipe() && w->view().bypass && !w->wipe_icons()->isHidden() && near_half(none, none_again, false) && near_half(none, none_again, true);
        press(Qt::CTRL | Qt::Key_W);
        pump_until([&] { return w->wipe_showing(); }, Clock::now() + std::chrono::seconds(60));
        w->action(Act::WithoutFilm)->trigger();
        settle(1500);
        const NavImage film_again = canvas_now();
        check("film_wipe_off", left_on && !w->wipe() && !w->view().bypass && w->wipe_icons()->isHidden() && half_same(film, film_again, false) &&
                                   half_same(film, film_again, true), std::format("left_on={}", left_on));
        w->action(Act::Undo)->trigger();   // the film
        settle(1500);
        w->set_mode(Mode::Compare);
        picked({0, 1});
        pictures_of(true, true);
    }

    // ---- edits: a film on photo 1 reaches its Compare picture
    {
        w->set_reference(w->source().photos[1]);   // the reference shows an edit of its photo too
        settle(100);
        pictures_of(true, true);
        const QImage base = cv->side(0).picture;
        w->set_mode(Mode::Loupe);
        click_cell_of(w->filmstrip(), 1);
        loaded();
        RenderSettings s = w->settings();
        s.film = "kodak_portra_400";
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{"film"});
        settle(200);
        w->set_mode(Mode::Compare);
        const bool changed = pump_until(
            [&] {
                const QImage& now = cv->side(0).picture;
                return has_picture(now) && now != base;
            },
            Clock::now() + std::chrono::seconds(120));
        check("edits", changed);
    }

    // ---- Ctrl+Z does not undo the mode
    {
        const Mode before = w->mode();
        press(Qt::CTRL | Qt::Key_Z);
        check("mode_is_not_history", w->mode() == before && before == Mode::Compare);
    }

    // ---- file_reference: a picture from outside
    {
        picked({2});
        settle(100);
        const fs::path png = parent / (stem + L"-reference.png");
        QImage made(900, 600, QImage::Format_RGB32);
        for (int y = 0; y < 600; ++y)
            for (int x = 0; x < 900; ++x) made.setPixel(x, y, qRgb(x * 255 / 899, y * 255 / 599, 90));
        const bool saved = made.save(QString::fromStdWString(png.wstring()));
        const fs::path now = w->source().photos[w->current()].path;
        QMimeData m;
        m.setUrls({QUrl::fromLocalFile(QString::fromStdWString(png.wstring()))});
        const bool taken = saved && drop_on(0, m);
        loaded();
        const auto& photos = w->source().photos;
        const ComparePair p = w->compare_shown();
        const bool in = photos.size() == 4 && p.first < 4 && photos[p.first].path.filename() == png.filename();
        const bool same = w->current() < photos.size() && photos[w->current()].path == now && w->mode() == Mode::Compare;
        const bool pictures = pump_until([&] { return !cv->side(0).picture.isNull() && has_picture(cv->side(1).picture); }, Clock::now() + std::chrono::seconds(60));
        settle(200);
        window_image(*w, dpr).save(QCoreApplication::applicationDirPath() + QStringLiteral("/selftest-compare-file.png"));
        check("file_reference", taken && in && same && pictures,
              std::format("saved={} taken={} photos={} in={} same={} pictures={}", saved, taken, photos.size(), in, same, pictures));
        std::error_code ec;
        fs::remove(png, ec);
    }

    // ---- click: a press changes nothing, a double click on the right opens the loupe
    {
        const ComparePair p = w->compare_shown();
        const auto dbl = [&](int side) {
            const Box cb = cv->picture_box(side);
            const QPoint at(cb.x + cb.w / 2, cb.y + cb.h / 2);
            click_on(cv, at);
            QMouseEvent e(QEvent::MouseButtonDblClick, QPointF(at), cv->mapToGlobal(QPointF(at)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(cv, &e);
            settle(60);
        };
        dbl(0);
        const bool left = w->mode() == Mode::Compare && w->current() == p.second && w->compare_shown().first == p.first;
        dbl(1);
        check("click", left && w->mode() == Mode::Loupe && w->current() == p.second, std::format("left={} mode={} current={}", left, int(w->mode()), w->current()));
    }
    close();

    // ---- config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same, std::format("user={},cc0={}", user, cc0_same));
    }
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
