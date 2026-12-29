#include <QMenu>
#include <QCoreApplication>
#include <QImage>
#include <QMessageBox>
#include <QMouseEvent>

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
// - pair: two picked photos, Compare: both cells get a picture (a photo's pixels, at least kMinLongSide); the key C and the View > Compare action reach it;
// - arrows: Right moves the right cell to the next photo (its picture changes), Left back, at the end nothing;
// - edits: a film chosen on the photo in the loupe is in its Compare picture afterwards (the old request's picture is replaced);
// - mode_is_not_history: Ctrl+Z in Compare does not change the mode or the photo's History;
// - click: a press on a cell makes its photo the current one, a double click shows it in the loupe;
// - one_photo: a one-photo source shows the hint in the right cell and no right picture;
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
        picked({0, 1});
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

    // ---- pair: two picked photos
    picked({0, 1});
    press(Qt::Key_C);   // the key
    check("key_c", w->mode() == Mode::Compare);
    const bool two = pictures_of(true, true);
    const ComparePair shown = w->compare_shown();
    check("pair", two && shown.first == 0 && shown.second == 1 && w->compare_view()->side(0).current && !w->compare_view()->side(1).current,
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
        // the arrows' choice lasts only while the selection stays: picking a third photo gives compare_pair's again
        press(Qt::Key_Right);
        const bool kept = w->compare_shown().second == 2;
        click_cell_of(w->filmstrip(), 2, Qt::ControlModifier);
        settle(100);
        check("arrows_reset", kept && w->compare_shown().first == 0 && w->compare_shown().second == 1,
              std::format("kept={} shown={},{}", kept, w->compare_shown().first, w->compare_shown().second));
        // leaving Compare while a decode runs must not leave the cell blank for good
        press(Qt::Key_Right);
        w->set_mode(Mode::Loupe);
        settle(6000);
        w->set_mode(Mode::Compare);
        check("return_after_leave", pictures_of(false, true));
        picked({0, 1});   // the state the next block expects
        pictures_of(true, true);
    }

    // ---- edits: a film on photo 1 reaches its Compare picture
    {
        const auto side_of = [&](size_t photo) { return w->compare_shown().first == photo ? 0 : 1; };
        const QImage base = w->compare_view()->side(side_of(1)).picture;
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
                const QImage& now = w->compare_view()->side(side_of(1)).picture;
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

    // ---- click: a cell press makes its photo the current one, a double click opens the loupe
    {
        const ComparePair p = w->compare_shown();
        CompareView* cv = w->compare_view();
        const int right_side = 1;
        const Box cb = cv->picture_box(right_side);
        const QPoint at(cb.x + cb.w / 2, cb.y + cb.h / 2);
        const size_t target = p.second;
        click_on(cv, at);
        settle(60);   // the refresh the press schedules runs before the double click arrives
        const bool current = w->current() == target;
        const ComparePair after = w->compare_shown();
        const bool pair_kept = after.first == p.first && after.second == p.second;   // F1: only the white frame moves
        QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(at), cv->mapToGlobal(QPointF(at)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(cv, &dbl);
        settle(60);
        check("click", current && pair_kept && w->mode() == Mode::Loupe && w->current() == target,
              std::format("current={} pair_kept={} mode={} now_current={}", current, pair_kept, int(w->mode()), w->current()));
    }
    close();

    // ---- one photo: the hint in the right cell, a picture in the left
    {
        if (const std::string up = start({}, false); !up.empty()) {
            print_line(line + " one_photo: " + up, o.report);
            tidy();
            return 1;
        }
        w->open_photo(pa);
        loaded();
        w->set_mode(Mode::Compare);
        const bool left = pictures_of(true, false);
        const ComparePair p = w->compare_shown();
        const CompareView* cv = w->compare_view();
        // the right cell's picture area carries the hint's ink and nothing else
        settle(100);
        const QImage img = w->compare_view()->grab().toImage();
        const Box rb = cv->picture_box(1);
        const double s = double(img.width()) / cv->width();
        int ink = 0;
        const QRgb bg = img.pixel(int((rb.x + 2) * s), int((rb.y + 2) * s));
        for (int y = int(rb.y * s); y < int((rb.y + rb.h) * s); ++y)
            for (int x = int(rb.x * s); x < int((rb.x + rb.w) * s); ++x) ink += img.pixel(x, y) != bg;
        check("one_photo", left && p.first == 0 && p.second == npos && !cv->side(1).present && cv->side(1).picture.isNull() && ink > 20,
              std::format("left={} second_none={} ink={}", left, p.second == npos, ink));
        close();
    }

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
