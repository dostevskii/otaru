#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QTime>
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/copy_settings.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kPhotoX = "Olympus_E-M1MarkIII_16bit_43.ORF";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A record as text with its write count left out (every write counts it up) and, when given, another position
std::string snap_text(const PhotoRecord& r, std::optional<size_t> position = {}) {
    Json j = record_json(r);
    j.erase("rev");
    if (position) j["position"] = *position;
    return j.dump();
}

RenderSettings settings_at(const PhotoRecord& r) { return r.position == 0 ? r.start : r.steps[r.position - 1].settings; }

std::string dump(const RenderSettings& s) { return render_settings_json(s).dump(); }

// SHA-256 of every file under dir but the thumbnails (written by worker threads) and the lock
std::map<std::wstring, QByteArray> tree_hashes(const fs::path& dir) {
    std::map<std::wstring, QByteArray> m;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::wstring rel = fs::relative(it->path(), dir, ec).wstring();
        if (rel.starts_with(L"previews") || rel.starts_with(L"catalog.lock")) continue;
        QFile f(QString::fromStdWString(it->path().wstring()));
        if (!f.open(QIODevice::ReadOnly)) continue;
        m[rel] = QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
    }
    return m;
}

// A key as Qt's shortcut path sends it (selftest_browse's): a ShortcutOverride to the focus widget, its key press when that
// takes it, else the window's action with that key fires
void press_key(MainWindow& w, QKeyCombination k) {
    QWidget* to = w.focusWidget() && w.focusWidget()->isVisible() ? w.focusWidget() : static_cast<QWidget*>(&w);
    QKeyEvent over(QEvent::ShortcutOverride, k.key(), k.keyboardModifiers());
    over.ignore();
    QCoreApplication::sendEvent(to, &over);
    if (over.isAccepted()) {
        QKeyEvent down(QEvent::KeyPress, k.key(), k.keyboardModifiers()), up(QEvent::KeyRelease, k.key(), k.keyboardModifiers());
        QCoreApplication::sendEvent(to, &down);
        QCoreApplication::sendEvent(to, &up);
        return;
    }
    for (size_t a = 0; a <= size_t(Act::ShowInExplorer); ++a)
        if (w.action(Act(a))->isEnabled() && w.action(Act(a))->shortcuts().contains(QKeySequence(k)))
            w.action(Act(a))->trigger();
}

// A left press and release on cell i of the strip, with the modifiers held
void click_cell(ThumbStrip* s, size_t i, Qt::KeyboardModifiers m) {
    const Box c = s->cell_rect(i);
    const QPointF p(c.x + c.w / 2.0, c.y + c.h / 2.0);
    for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent e(t, p, s->mapToGlobal(p), Qt::LeftButton, t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, m);
        QCoreApplication::sendEvent(s, &e);
    }
}

// Cell i's edited badge is drawn in img: the accent colour at a point of the disc between two of its white lines
bool has_badge(const QImage& img, const ThumbStrip& s, size_t i, double dpr) {
    const QRect r = device_box(&s, badge_box(s.cell_rect(i)), dpr);
    const QPoint p(r.center().x(), r.top() + int(r.height() * 0.375));
    const QColor got = img.pixelColor(p), want = style::colour(theme::kAccent);
    return std::abs(got.red() - want.red()) <= 3 && std::abs(got.green() - want.green()) <= 3 &&
           std::abs(got.blue() - want.blue()) <= 3;
}

QImage badge_pixels(const QImage& img, const ThumbStrip& s, size_t i, double dpr) {
    return img.copy(device_box(&s, badge_box(s.cell_rect(i)), dpr));
}

}  // namespace

// --selftest-library <CC0 folder> --data-dir <d> (plan 14 task 7, P14-R2..R10): the library features end to end on the real
// window with Qt events. <CC0 folder> is read only: three of its photos (and a fourth) are copied into folders beside <d>
// (<stem>-photos, -xtra, -xchg), the test catalog A is <d> (run_selftest cleans it, start and end), B = <stem>-2.otaru is Save
// As's target, <stem>-3.otaru a non-empty folder, <stem>-app.json the window's scratch app.json; everything is deleted by exact
// name at the end. Windows: W1 (new catalog A), W2 (A again), W3 (A again); Save As moves W3 to B and back to A.
// Checks, in order:
// - import (W1): a new catalog: no photos, title "Otaru - <name>"; import_folder: 3 photos, the source named as the catalog,
//   "3 new · 0 already there"; again: "0 new · 3 already there", still 3;
// - select: click, Ctrl+click, Shift+click, a plain click, Ctrl+A, Ctrl+D on the real cells and the head's "N selected"; a new
//   source clears it; with a value box open Ctrl+A selects the box's text and the cells stay;
// - copy_window: nothing copied: "Nothing copied" and no step; photo 1 (film, grain, exposure edited) Ctrl+C: the window
//   copy_dialog (twelve boxes, the look ones checked, Check None turns Copy off, Check All), Grain, Exposure and White Balance
//   unchecked, Copy: copied(), app.json's copy_sections without grain; Ctrl+Shift+C copies again with no window;
// - paste_multi: photos 2 and 3 selected, Ctrl+V: one step "paste_settings" each with one lib id, one journal group, the History of
//   the open photo names it, grain, grain_seed, auto_exposure and ae_ev stayed, photo 3 opened holds paste_settings(its start, ...);
// - edited_mark: the badge of photo 1 and (a paste, never opened) photo 3 drawn, photo 3's cell pixels changed;
// - undo_group: Ctrl+Z in the grid takes both back (record bytes), Ctrl+Y brings them back to the byte; an own step on photo 3, then
//   Ctrl+Z in the grid skips photo 3 ("1 skipped"); Develop Ctrl+Z on photo 3 undoes its own step, then the group; Ctrl+Y redoes;
// - restart (W2): the journal and the group are there, Ctrl+Z in the grid undoes them again, the badges are read from the records;
// - paste_edges: no selection pastes to the open photo as a one-photo library group (final fix F-I2: the grid's Ctrl+Z takes it
//   back, Ctrl+Y brings it back), pasted again "unchanged"; a selection holding the source skips it; Reset takes the badge away;
// - arrow_keys (final review I1): Right / Left move the selection to the photo shown, as a plain click;
// - import_files (W2): "1 new · 1 already there", 4 photos; old_record: a version 7 record opens and its bytes stay;
// - save: an edit, Ctrl+S: "Saved · HH:MM", the title, the I overlay's name, File's first line; the window closed (the old
//   record's bytes as they were);
// - reopen (W3): the 4 photos and the edit are there; the old record is written as version 8 after an edit;
// - changed_file: a touched file updates its list entry once ("File changed"); a deleted one: the cell shows no preview, the load
//   error is on the info line and the app stays up;
// - save_as: Save Catalog As B: B open (title, File line, photos, edits, no previews\), A's files the same by SHA-256, the next
//   edit only in B; a non-empty target: an error box and B still open; A again from Open Recent;
// - final_fixes (final review): M2 a failed-to-load open photo with a record is pasted to through its History and Ctrl+S keeps it,
//   M3 a paste made while the open photo decodes is metered with auto exposure, M4 a Develop redo of a group that is not the
//   journal's next leaves the group's other photos, M1 a blocked open record is skipped (not counted), T7-1 in save_as: Ctrl+S
//   and Save As do not rewrite a recorded open photo (A's SHA-256 equal);
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; the CC0 folder the same.
// Exit 0 when every check passes, else 1.
int selftest_library(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-library: usage error: --selftest-library <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), full = parent / (stem + L"-3.otaru"), full_file = full / L"x.txt";
    const fs::path photos_dir = parent / (stem + L"-photos"), extra_dir = parent / (stem + L"-xtra"),
                   chg_dir = parent / (stem + L"-xchg"), app_json = parent / (stem + L"-app.json");
    const std::vector<std::pair<fs::path, fs::path>> copies{
        {cc0 / kPhotoA, photos_dir / kPhotoA}, {cc0 / kPhotoB, photos_dir / kPhotoB}, {cc0 / kPhotoC, photos_dir / kPhotoC},
        {cc0 / kPhotoX, extra_dir / kPhotoX},  {cc0 / kPhotoX, chg_dir / L"changed.ORF"}};
    const fs::path gone_file = chg_dir / L"gone.ARW";
    for (const auto& [from, to] : copies)
        if (!fs::is_regular_file(from)) {
            print_line("selftest-library: not a CC0 sample: " + u8(from), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& s : {photos_dir, extra_dir, chg_dir, full, b}) {
            const std::string why = s == photos_dir || s == extra_dir || s == chg_dir ? data_dir_refusal(s, root, args)
                                                                                      : catalog_dir_refusal(s, root, args);
            if (!why.empty()) {
                print_line("selftest-library: data-dir refused: " + why, o.report);
                return 1;
            }
        }
    }
    const auto tidy = [&] {   // by exact name, folders only when empty
        clean_data_dir(b, root);
        std::error_code ec;
        for (const fs::path& f : {full_file, gone_file, app_json}) fs::remove(f, ec);
        for (const auto& [from, to] : copies) fs::remove(to, ec);
        for (const fs::path& d : {full, photos_dir, extra_dir, chg_dir}) fs::remove(d, ec);
    };
    tidy();   // a run that stopped half-way
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(400);
    std::string line = "selftest-library:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    std::error_code ec;
    for (const fs::path& d : {photos_dir, extra_dir, chg_dir}) fs::create_directories(d, ec);
    for (const auto& [from, to] : copies) fs::copy_file(from, to, ec);
    if (ec) {
        print_line("selftest-library: cannot copy the CC0 photos: " + ec.message(), o.report);
        tidy();
        return 1;
    }

    // The windows, one at a time (declared before them: their hooks write these)
    std::vector<FrameTimes> seen;
    std::vector<QString> box_texts;
    size_t errors = 0, dialogs = 0;
    std::function<bool(CopyDialog&)> copy_hook;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);   // as main restores it, before the first save of app.json
        n->show_box = [&](QMessageBox& m) { box_texts.push_back(m.text()); };
        n->show_copy_dialog = [&](CopyDialog& d) {
            ++dialogs;
            return copy_hook ? copy_hook(d) : false;
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {   // closed (records flushed, catalog let go), then destroyed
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
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(40));
    };
    const auto press = [&](QKeyCombination k) { press_key(*w, k); };
    const auto strip = [&] { return w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell(strip(), i, m); };
    const auto open_at = [&](size_t i) {   // a plain click on the cell, its photo loaded
        click(i);
        return loaded();
    };
    const auto index_of = [&](const fs::path& p) -> size_t {   // in the source, as the list sorts them
        const std::vector<PhotoRef>& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == normal_path(p)) return i;
        return size_t(-1);
    };
    const auto ref_of = [&](const fs::path& p) {   // the catalog list's value
        for (const PhotoRef& r : w->catalog()->photos())
            if (r.path == normal_path(p)) return r;
        return PhotoRef{};
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto position_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? int(r->position) : -1;
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {   // a settings change, as the panel makes it
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto fresh = [](const PhotoRef& p) {
        RenderSettings s = app_default_settings();
        s.grain_seed = grain_seed_of(p);
        s.marks.leak.seed = leak_seed_of(p);
        s.auto_exposure = true;   // plan 25c (P25c-R9): as the window's, a photo with no record starts automatic
        return s;
    };
    const auto live_of = [&](RenderSettings s) {   // plan 25c: a History entry as the screen shows it (the switch's auto_exposure)
        s.auto_exposure = w->auto_exposure();
        return s;
    };
    const auto text_pasted = [&](size_t changed, size_t unchanged) {
        return qtr(Str::StatusPasted).arg(qtr(changed == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(changed))).arg(qulonglong(unchanged)).toStdWString();
    };
    const auto text_walked = [&](bool undo, size_t photos, size_t skipped) {
        return qtr(undo ? Str::StatusUndone : Str::StatusRedone)
            .arg(qtr(photos == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(photos)))
            .arg(qulonglong(skipped))
            .toStdWString();
    };
    const auto text_imported = [&](size_t fresh_n, size_t there) {
        return qtr(Str::StatusImported).arg(qulonglong(fresh_n)).arg(qulonglong(there)).toStdWString();
    };
    const auto head_has = [&](size_t n) {
        const std::wstring want = qtr(Str::StripSelected).arg(QString::number(n)).toStdWString();
        return w->strip_card()->head().find(want) != std::wstring::npos;
    };
    const auto head_none = [&] { return w->strip_card()->head().find(L"selected") == std::wstring::npos; };
    const auto picked = [&](std::initializer_list<size_t> want) {
        return strip()->selection().indices() == std::vector<size_t>(want) &&
               w->grid()->selection().indices() == std::vector<size_t>(want);
    };
    const auto title_ok = [&] { return w->windowTitle() == qs(catalog_title(w->catalog()->name())); };
    const auto file_menu = [&] {
        QAction* f = w->menuBar()->actions().value(0);
        return f ? f->menu() : nullptr;
    };

    // ---- W1: a new catalog A
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-library: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    const double dpr = w->devicePixelRatioF();
    if (!strip()->isVisible()) w->set_filmstrip(true);

    // import
    {
        const bool empty = w->source().photos.empty() && w->catalog()->photos().empty() && title_ok() &&
                           w->catalog()->name() == stem;
        w->import_folder(photos_dir);
        const bool three = w->source().photos.size() == 3 && w->catalog()->photos().size() == 3 &&
                           w->source().name == w->catalog()->name() && w->status() == text_imported(3, 0) && w->current() == 0 &&
                           index_of(photos_dir / kPhotoA) == 0 && index_of(photos_dir / kPhotoB) == 1 &&
                           index_of(photos_dir / kPhotoC) == 2;
        loaded();
        w->import_folder(photos_dir);
        const bool again = w->status() == text_imported(0, 3) && w->source().photos.size() == 3 &&
                           w->catalog()->photos().size() == 3;
        loaded();
        check("import", empty && three && again && title_ok(), std::format("empty={},three={},again={}", empty, three, again));
    }
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];

    // --pictures <dir>: the window pictures (plan 14 task 7 step 5), no checks. P3 is the CC0 Sony 7M4 shown.
    if (!o.pictures.empty()) {
        fs::create_directories(o.pictures, ec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-11-27_window_lib14-" + widen(std::string(what) + "-" + tag) +
                                                          L"_plan14-task7.png")).wstring());
        };
        std::optional<NavImage> frame;
        const auto settled = [&] {   // the photo's cards and canvas are final, then a canvas copy
            const bool cards = pump_until([&] { return w->cards_complete(); }, Clock::now() + std::chrono::seconds(120));
            settle(300);
            frame.reset();
            w->capture_canvas([&frame](const NavImage& n) { frame = n; });
            return cards && pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        };
        bool ok = open_at(2);
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        settle(1500);
        copy_hook = [&](CopyDialog& d) {
            d.show();
            settle(300);
            ok = ok && d.grab().toImage().save(name("copy"));
            return false;
        };
        press(Qt::CTRL | Qt::Key_C);
        copy_hook = {};
        ok = ok && dialogs == 1;
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the mask as it is, no window
        click(0);
        click(1, Qt::ControlModifier);
        press(Qt::CTRL | Qt::Key_V);
        click(2);
        loaded();
        press(Qt::CTRL | Qt::Key_A);
        ok = ok && settled() && window_image(*w, dpr, &*frame).save(name("strip"));
        QMenu* menu = file_menu();
        if (ok && menu) {
            QImage img = window_image(*w, dpr, &*frame);
            menu->ensurePolished();
            menu->resize(menu->sizeHint());
            const QRect bar = w->menuBar()->actionGeometry(w->menuBar()->actions().value(0));
            menu->render(&img, w->menuBar()->mapTo(w.get(), bar.bottomLeft()));
            ok = img.save(name("catalog"));
        } else {
            ok = false;
        }
        close();
        tidy();
        print_line(std::string("selftest-library: pictures ") + (ok ? "PASS" : "FAIL"), o.report);
        return ok ? 0 : 1;
    }

    // select
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        click(0);
        note("click", picked({0}) && w->current() == 0 && head_none());
        click(2, Qt::ControlModifier);
        note("ctrl", picked({0, 2}) && w->current() == 0 && head_has(2));
        click(1, Qt::ShiftModifier);   // from the last Ctrl click (cell 2) to 1
        note("shift", picked({1, 2}) && w->current() == 0 && head_has(2));
        click(2);
        const bool opened = loaded();
        note("plain", picked({2}) && w->current() == 2 && opened && head_none());
        press(Qt::CTRL | Qt::Key_A);
        note("ctrl_a", picked({0, 1, 2}) && head_has(3));
        press(Qt::CTRL | Qt::Key_D);
        note("ctrl_d", picked({}) && head_none());
        press(Qt::CTRL | Qt::Key_A);
        w->open_folder(photos_dir);   // a new source
        loaded();
        note("new_source", picked({}) && w->source().name == photos_dir.filename().wstring());
        w->show_catalog_photos();
        loaded();
        note("back", picked({}) && w->source().name == w->catalog()->name());
        // a value box open: Ctrl+A is the box's
        open_at(0);
        click(1, Qt::ControlModifier);
        SliderRow* row = w->adjustments().slider("exposure_ev");
        const QPointF centre = row->value_rect().center();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent e(t, centre, row->mapToGlobal(centre), Qt::LeftButton,
                          t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(row, &e);
        }
        QLineEdit* ed = row->editor();
        note("box_open", ed != nullptr);
        if (ed) {
            ed->setFocus();
            press(Qt::CTRL | Qt::Key_A);
            note("box_ctrl_a", !ed->text().isEmpty() && ed->selectedText() == ed->text() && picked({0, 1}));
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(ed, &esc);
            if (row->editor()) {   // the box would not close on Escape: commit it (nothing typed)
                QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(row->editor(), &ret);
            }
            note("box_closed", row->editor() == nullptr);
        }
        press(Qt::CTRL | Qt::Key_A);
        note("after_box", picked({0, 1, 2}));
        press(Qt::CTRL | Qt::Key_D);
        check("select", why.empty(), why);
    }

    // copy_window
    CopyMask want_mask = 0;
    RenderSettings source_settings;
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        press(Qt::CTRL | Qt::Key_D);
        const size_t steps0 = w->history().steps();
        press(Qt::CTRL | Qt::Key_V);
        note("nothing", w->status_is(Str::StatusNothingCopied) && w->history().steps() == steps0 && !w->copied());
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.3; });
        const RenderSettings edited = w->settings();
        copy_hook = [&](CopyDialog& d) {
            const auto box_of = [&](CopyGroup g) {
                for (QCheckBox* c : d.findChildren<QCheckBox*>())
                    if (c->text() == qtr(copy_group_title(g)).replace(QLatin1Char('&'), QStringLiteral("&&"))) return c;   // the box escapes "&" (Crop & Rotate)
                return static_cast<QCheckBox*>(nullptr);
            };
            QPushButton* copy = d.findChild<QPushButton*>(QStringLiteral("copy"));
            QPushButton* none = d.findChild<QPushButton*>(QStringLiteral("check_none"));
            QPushButton* all_boxes = d.findChild<QPushButton*>(QStringLiteral("check_all"));
            note("dialog_name", d.objectName() == QStringLiteral("copy_dialog") && d.findChildren<QCheckBox*>().size() == int(kCopyGroups + kCopyParts) &&   // plan 29: and the five parts' boxes
                                    copy && none && all_boxes);
            if (!copy || !none || !all_boxes) return false;
            note("dialog_initial", d.mask() == look_mask() && !box_of(CopyGroup::Exposure)->isChecked() &&
                                       !box_of(CopyGroup::WhiteBalance)->isChecked() && box_of(CopyGroup::Grain)->isChecked());
            none->click();
            note("dialog_none", d.mask() == 0 && !copy->isEnabled());
            all_boxes->click();
            note("dialog_all", d.mask() == (CopyMask(1) << kCopyGroups) - 1 && copy->isEnabled());
            // all but Exposure, White Balance, Grain and (plan 15, P15-R6: look_mask leaves them out) Date Stamp and Light Leak (plan 15c: and Crop; plan 20: and Lens; plan 21: and Transform) = the look bundle without Grain
            for (const CopyGroup g : {CopyGroup::Exposure, CopyGroup::WhiteBalance, CopyGroup::Grain, CopyGroup::DateStamp, CopyGroup::LightLeak, CopyGroup::Crop,
                                      CopyGroup::Lens, CopyGroup::Transform, CopyGroup::Masks})   // plan 24: and Masks
                box_of(g)->setChecked(false);
            return true;
        };
        press(Qt::CTRL | Qt::Key_C);
        copy_hook = {};
        want_mask = look_mask() & ~(CopyMask(1) << unsigned(CopyGroup::Grain));
        note("copied", dialogs == 1 && w->copied() && w->copied()->photo == P1 && w->copied()->settings == edited &&
                           w->copied()->mask == want_mask && w->copy_mask() == want_mask);
        const AppConfig saved = load_app_config(app_json);
        std::vector<std::string> ids;
        try {
            const Json config = Json::parse(bytes_of(app_json));
            for (const Json& id : config.at("copy_sections")) ids.push_back(id.get<std::string>());
        } catch (const std::exception&) {
            ids.push_back("unreadable");
        }
        note("app_json", saved.copy_mask == want_mask && !ids.empty()&& std::find(ids.begin(), ids.end(), "grain") == ids.end() &&
                             std::find(ids.begin(), ids.end(), "film_paper") != ids.end());
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.2; });
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);
        source_settings = w->settings();
        note("silent", dialogs == 1 && w->copied() && w->copied()->settings == source_settings && w->copied()->mask == want_mask &&
                           source_settings != edited);
        check("copy_window", why.empty(), why);
    }
    const RenderSettings start2 = fresh(P2), start3 = fresh(P3);
    const RenderSettings pasted2 = paste_settings(start2, source_settings, want_mask),
                         pasted3 = paste_settings(start3, source_settings, want_mask);

    // arrow_keys (final review I1)
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        click(2, Qt::ControlModifier);
        note("two", picked({0, 2}));
        press(Qt::Key_Right);
        loaded();
        note("right", w->current() == 1 && picked({1}));
        press(Qt::Key_Left);
        loaded();
        note("left", w->current() == 0 && picked({0}));
        check("arrow_keys", why.empty(), why);
    }

    // paste_multi
    std::string after2, after3;
    uint64_t group_id = 0;
    QImage before_cell3;
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(1);
        click(2, Qt::ControlModifier);
        note("select", picked({1, 2}) && w->current() == 1 && !record(P3));
        settle(80);
        const QImage img0 = window_image(*w, dpr);
        before_cell3 = badge_pixels(img0, *strip(), 2, dpr);
        const bool badge_before = has_badge(img0, *strip(), 0, dpr) && !has_badge(img0, *strip(), 2, dpr);
        press(Qt::CTRL | Qt::Key_V);
        note("status", w->status() == text_pasted(2, 0));
        note("journal", w->journal()->size() == 1 && w->journal()->position() == 1 && w->journal()->to_undo() &&
                            w->journal()->photos_of(w->journal()->to_undo()->id) == std::vector<PhotoRef>{P2, P3});   // plan 14b: the journal's group file holds the photos
        group_id = w->journal()->to_undo() ? w->journal()->to_undo()->id : 0;
        for (const auto& [p, want] : {std::pair{P2, pasted2}, std::pair{P3, pasted3}}) {
            const std::optional<PhotoRecord> r = record(p);
            const bool ok = r && r->steps.size() == 1 && r->position == 1 && r->steps[0].control == "paste_settings" &&
                            r->steps[0].lib == group_id && group_id != 0 && dump(settings_at(*r)) == dump(want) &&
                            r->start == fresh(p);
            note(p == P2 ? "record2" : "record3", ok);
        }
        note("history", w->history().steps() == 1 && w->history_list()->rows() == 2 &&
                            w->history_list()->text(1) == std::wstring(tr(Str::StepPaste)));
        const RenderSettings& s2 = w->settings();
        note("kept", s2.film == "kodak_portra_400" && s2.grain_rms_scale == start2.grain_rms_scale && s2.grain_seed == start2.grain_seed &&
                         w->history().current().auto_exposure == start2.auto_exposure && s2.ae_ev == start2.ae_ev && s2.exposure_ev == start2.exposure_ev);
        settle(120);
        const QImage img1 = window_image(*w, dpr);
        const bool badges = badge_before && has_badge(img1, *strip(), 0, dpr) && has_badge(img1, *strip(), 2, dpr) &&
                            has_badge(img1, *strip(), 1, dpr) && badge_pixels(img1, *strip(), 2, dpr) != before_cell3;
        note("edited_mark", badges);
        after2 = snap(P2);
        const bool open3 = open_at(2);
        const RenderSettings& s3 = w->settings();
        note("open3", open3 && w->history().steps() == 1 && w->history().step(0).control == "paste_settings" &&
                          w->history().step(0).lib == group_id && dump(s3) == dump(live_of(pasted3)) &&
                          s3.grain_rms_scale == start3.grain_rms_scale && s3.grain_seed == start3.grain_seed);
        after3 = snap(P3);
        check("paste_multi", why.empty(), why);
    }

    // undo_group: the open photo is photo 3
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const auto at_start = [&](const PhotoRef& p, const RenderSettings& start) {
            const std::optional<PhotoRecord> r = record(p);
            return r && r->position == 0 && dump(settings_at(*r)) == dump(start);
        };
        const auto at_position = [](const std::string& text, size_t position) {   // a record's text at another position
            Json j = Json::parse(text);
            j["position"] = position;
            return j.dump();
        };
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        note("undo_status", w->status() == text_walked(true, 2, 0));
        note("undo2", at_start(P2, start2) && snap(P2) == at_position(after2, 0));
        note("undo3", at_start(P3, start3) && dump(w->history().current()) == dump(start3) && w->history().position() == 0 &&
                          snap(P3) == at_position(after3, 0));
        note("undo_journal", w->journal()->position() == 0 && w->journal()->size() == 1);
        press(Qt::CTRL | Qt::Key_Y);
        note("redo_status", w->status() == text_walked(false, 2, 0));
        note("redo", snap(P2) == after2 && snap(P3) == after3 && dump(w->history().current()) == dump(pasted3) &&
                         w->journal()->position() == 1);
        // an own step on photo 3, then the grid's Ctrl+Z: photo 3 skipped
        w->set_mode(Mode::Develop);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.4; });
        const RenderSettings own3 = w->settings();
        note("own_step", w->history().steps() == 2 && w->history().position() == 2 && own3 != pasted3);
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        note("skip_status", w->status() == text_walked(true, 1, 1));
        note("skip", at_start(P2, start2) && w->history().steps() == 2 && w->history().position() == 2 &&
                         w->settings() == own3 && w->journal()->position() == 0);
        // Develop's Ctrl+Z on photo 3: its own step, then the group (photo 2 is already back: skipped)
        w->set_mode(Mode::Develop);
        press(Qt::CTRL | Qt::Key_Z);
        note("develop_own", w->history().position() == 1 && dump(w->settings()) == dump(live_of(pasted3)));
        press(Qt::CTRL | Qt::Key_Z);
        note("develop_group", w->history().position() == 0 && dump(w->settings()) == dump(live_of(start3)) && at_start(P2, start2) &&
                                  w->status() == text_walked(true, 1, 1));
        press(Qt::CTRL | Qt::Key_Y);
        note("develop_redo", w->history().position() == 1 && dump(w->settings()) == dump(live_of(pasted3)) && snap(P2) == after2 &&
                                 w->journal()->position() == 1 && w->status() == text_walked(false, 2, 0));
        check("undo_group", why.empty(), why);
    }

    // restart: the window closed, the catalog opened again
    const bool closed1 = close();
    check("closed", closed1);
    if (const std::string up = start(a, /*create=*/false); !up.empty()) {
        print_line(line + " restart: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        note("list", w->source().photos.size() == 3 && w->source().name == w->catalog()->name() && title_ok());
        note("journal", w->journal()->size() == 1 && w->journal()->position() == 1);
        loaded();
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        const std::optional<PhotoRecord> r2 = record(P2), r3 = record(P3);
        note("status", w->status() == text_walked(true, 2, 0));
        note("undone", r2 && r3 && r2->position == 0 && r3->position == 0 && dump(settings_at(*r2)) == dump(start2) &&
                           dump(settings_at(*r3)) == dump(start3) && w->journal()->position() == 0);
        // the badges are read from the records by the worker thread
        const EditedMarks* marks = w->edited_marks();
        const bool known = marks && pump_until([&] { return marks->get(photo_key(P1)).has_value(); },
                                               Clock::now() + std::chrono::seconds(10));
        note("marks", known && marks->get(photo_key(P1)).value_or(false) && !marks->get(photo_key(P2)).value_or(true));
        w->set_mode(Mode::Develop);
        settle(120);
        const QImage img = window_image(*w, dpr);
        note("badge1", has_badge(img, *strip(), 0, dpr) && !has_badge(img, *strip(), 1, dpr) && !has_badge(img, *strip(), 2, dpr));
        check("restart", why.empty(), why);
    }

    // paste_edges (the group is undone: photos 2 and 3 at their starts)
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the saved mask, photo 1's settings (the copy is not kept over a restart)
        note("recopied", w->copied() && w->copied()->photo == P1 && w->copied()->mask == want_mask &&
                             w->copied()->settings == w->settings());
        const RenderSettings p1_now = w->settings();
        const RenderSettings pasted2b = paste_settings(start2, p1_now, want_mask), pasted3b = paste_settings(start3, p1_now, want_mask);
        const std::string p1_snap = snap(P1);
        open_at(1);
        press(Qt::CTRL | Qt::Key_D);
        press(Qt::CTRL | Qt::Key_V);
        const LibraryGroup* one = w->journal()->to_undo();
        note("one", w->status() == text_pasted(1, 0) && w->history().steps() == 1 && one && w->history().step(0).lib == one->id &&
                        w->history().step(0).control == "paste_settings" && dump(w->settings()) == dump(live_of(pasted2b)) &&
                        w->journal()->size() == 1 && w->journal()->position() == 1 && w->journal()->photos_of(one->id) == std::vector<PhotoRef>{P2});
        // F-I2: the grid's Ctrl+Z takes the one-photo paste back, Ctrl+Y brings it back
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        note("one_undo", w->status() == text_walked(true, 1, 0) && w->history().position() == 0 && w->journal()->position() == 0);
        press(Qt::CTRL | Qt::Key_Y);
        note("one_redo", w->status() == text_walked(false, 1, 0) && w->history().position() == 1 && dump(w->settings()) == dump(live_of(pasted2b)) &&
                             w->journal()->position() == 1);
        w->set_mode(Mode::Develop);
        press(Qt::CTRL | Qt::Key_V);
        note("twice", w->status() == text_pasted(0, 1) && w->history().steps() == 1);
        press(Qt::CTRL | Qt::Key_A);   // the source photo 1 is in it
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_V);
        const std::optional<PhotoRecord> r3 = record(P3);
        // two targets (photo 1, the source, is left out): a library step of the one that changed, the other unchanged
        const LibraryGroup* newest = w->journal()->to_undo();
        note("source_skipped", w->status() == text_pasted(1, 1) && snap(P1) == p1_snap && r3 && r3->steps.size() == 1 &&
                                   newest && r3->steps[0].lib == newest->id && w->journal()->photos_of(newest->id) == std::vector<PhotoRef>{P3} &&
                                   w->journal()->size() == 2 && w->journal()->position() == 2 &&
                                   dump(settings_at(*r3)) == dump(pasted3b));
        // Reset takes photo 1's badge away
        press(Qt::CTRL | Qt::Key_D);
        open_at(0);
        settle(120);
        const bool had = has_badge(window_image(*w, dpr), *strip(), 0, dpr);
        w->adjustments().reset_photo();
        settle(150);
        note("reset", had && !has_badge(window_image(*w, dpr), *strip(), 0, dpr));
        check("paste_edges", why.empty(), why);
    }

    // import_files, old_record
    const fs::path extra_file = extra_dir / kPhotoX;
    std::string old_text;
    PhotoRef P4;
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        w->import_files({photos_dir / kPhotoA, extra_file});
        loaded();
        note("status", w->status() == text_imported(1, 1));
        note("list", w->source().photos.size() == 4 && w->catalog()->photos().size() == 4 &&
                         w->source().name == w->catalog()->name() && index_of(extra_file) != size_t(-1));
        P4 = ref_of(extra_file);
        // a hand-made version 7 record of the fourth photo: the start, one film step
        PhotoRecord rec{P4, fresh(P4), {}, 1, false, 0};
        HistoryStep step;
        step.control = "film";
        step.settings = fresh(P4);
        step.settings.film = "kodak_portra_400";
        rec.steps.push_back(step);
        Json j = record_json(rec);
        j["version"] = 7;
        j["start"].erase("marks");   // plan 15: a key of format 10, refused in 1..9
        j["start"].erase("geometry");   // plan 15c: a key of format 11, refused in 1..10
        j["start"].erase("scene");      // plan 18: a key of format 13, refused in 1..12
        j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
        j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
        j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
        j["rev"] = 1;
        old_text = j.dump();
        fs::create_directories(w->edits()->dir(), ec);
        const fs::path old_file = w->edits()->dir() / (photo_key(P4) + ".json");
        std::ofstream(old_file, std::ios::binary) << old_text;
        note("written", bytes_of(old_file) == old_text);
        const bool opened = open_at(index_of(extra_file));
        note("opened", opened && w->history().steps() == 1 && w->history().step(0).control == "film" &&
                           w->settings().film == "kodak_portra_400" && w->history().step(0).lib == 0);
        w->edits()->flush();
        settle(200);
        note("unchanged_open", bytes_of(old_file) == old_text);
        open_at(0);
        w->edits()->flush();
        settle(200);
        note("unchanged_switch", bytes_of(old_file) == old_text);
        check("old_record", why.empty(), why);
    }

    // save: an edit and Ctrl+S
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(1);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.5; });
        const RenderSettings edited2 = w->settings();
        press(Qt::CTRL | Qt::Key_S);
        const QTime now = QTime::currentTime();
        bool time_ok = false;
        for (const int d : {0, -1, 1}) {
            const QTime t = now.addSecs(60 * d);
            time_ok = time_ok || w->status() == saved_text(t.hour(), t.minute());
        }
        note("saved", time_ok);
        const std::optional<PhotoRecord> r2 = record(P2);
        note("record", r2 && dump(settings_at(*r2)) == dump(edited2));
        note("title", title_ok() && w->windowTitle().indexOf(QString::fromStdWString(P2.path.filename().wstring())) < 0);
        press(Qt::Key_I);
        note("overlay", w->info_overlay() == InfoOverlay::Info1 &&
                            overlay_lines(w->info_overlay(), w->photo().filename().wstring(), 0, 0, {}).at(0) == w->photo().filename().wstring());
        press(Qt::Key_I);
        press(Qt::Key_I);
        note("overlay_off", w->info_overlay() == InfoOverlay::Off);
        QMenu* menu = file_menu();
        QAction* line_action = menu ? menu->actions().value(0) : nullptr;
        QAction* rule = menu ? menu->actions().value(1) : nullptr;
        note("menu_line", line_action && !line_action->isEnabled() && rule && rule->isSeparator() &&
                              line_action->text() == (qtr(Str::CatalogLocation) + QString::fromStdWString(w->catalog()->dir().wstring())).replace(u'&', QStringLiteral("&&")));
        check("save", why.empty(), why);
        check("closed2", close());
    }
    const fs::path old_file = a / L"edits" / (photo_key(P4) + ".json");
    check("old_unchanged_close", bytes_of(old_file) == old_text);

    // ---- W3: reopen
    if (const std::string up = start(a, /*create=*/false); !up.empty()) {
        print_line(line + " reopen: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        note("list", w->source().photos.size() == 4 && w->catalog()->photos().size() == 4 && w->source().name == w->catalog()->name());
        const std::optional<PhotoRecord> r2 = record(P2);
        note("edit_there", r2 && r2->steps.size() == 2 && r2->position == 2 && r2->steps[1].control == "exposure_ev");
        loaded();
        // the version 7 record: an edit writes it as version 9 (plan 14b), its old step still without a lib
        open_at(index_of(extra_file));
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.1; });
        w->edits()->flush();
        settle(200);
        Json j;
        try {
            j = Json::parse(bytes_of(old_file));
        } catch (const std::exception&) {
        }
        note("v9", j.value("version", 0) == kRecordVersion && j.contains("steps") && j["steps"].size() == 2 && !j["steps"][0].contains("lib") &&
                       j.value("position", size_t(0)) == 2);
        check("reopen", why.empty(), why);
    }

    // changed_file
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const fs::path changed = chg_dir / L"changed.ORF";
        std::ofstream(gone_file, std::ios::binary) << "This is a text file, not a RAW.\n";
        w->import_files({changed});
        const bool first_open = loaded();
        const size_t before_gone = errors;
        w->import_files({gone_file});   // a file that cannot be read: its photo does not load
        const bool gone_failed = pump_until([&] { return errors > before_gone; }, Clock::now() + std::chrono::seconds(20));
        note("imported", first_open && gone_failed && w->catalog()->photos().size() == 6);
        const size_t gone_at = index_of(gone_file), changed_at = index_of(changed);
        note("indices", gone_at != size_t(-1) && changed_at != size_t(-1));
        // changed: touched (its time later), opened from the list: the entry and the source take the new value, once
        const PhotoRef was = ref_of(changed);
        open_at(0);
        fs::last_write_time(changed, fs::last_write_time(changed) + std::chrono::seconds(7), ec);
        const PhotoRef now = photo_ref(changed);
        note("touched", now.mtime_ms != was.mtime_ms && !ec);
        click(changed_at);
        const bool says = w->status_is(Str::StatusFileChanged);
        loaded();
        size_t entries = 0;
        for (const PhotoRef& r : w->catalog()->photos()) entries += r.path == normal_path(changed);
        note("updated", says && ref_of(changed) == now && entries == 1 && w->source().photos[changed_at] == now &&
                            w->photo() == normal_path(changed));
        // gone: no thumbnail (the text file), then deleted; the cell says why, the photo's load fails, the app stays up
        const bool no_preview = pump_until([&] { return strip()->cell(gone_at) == ThumbStrip::Cell::NoPreview; },
                                           Clock::now() + std::chrono::seconds(20));
        fs::remove(gone_file, ec);
        open_at(0);
        const size_t before = errors;
        click(gone_at);
        const bool failed = pump_until([&] { return errors > before; }, Clock::now() + std::chrono::seconds(20));
        // plan 28 R2: a file that is gone says "Photo file not found: <name>. …" (the cell is the missing badge's too), not the decoder's text
        const std::wstring not_found_head(tr(Str::PhotoNotFound).substr(0, tr(Str::PhotoNotFound).find(L"%1")));
        note("deleted", no_preview && failed && w->status().starts_with(not_found_head) && w->photo().empty() &&
                            w->catalog()->photos().size() == 6 && strip()->cell(gone_at) == ThumbStrip::Cell::NoPreview);
        const bool again = open_at(changed_at);
        note("stays_up", again && w->photo() == normal_path(changed) && w->catalog()->photos().size() == 6);
        check("changed_file", why.empty(), why);
    }

    // save_as: the open photo has a record, and neither Ctrl+S nor Save As rewrites it (T7-1: A's files the same by SHA-256)
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const fs::path changed = chg_dir / L"changed.ORF";
        const bool p2_open = open_at(index_of(P2.path)) && record(P2).has_value();   // a RECORDED open photo
        w->edits()->flush();
        settle(200);
        const auto hashes_a = tree_hashes(a);
        w->save_catalog();
        settle(200);
        note("save_unchanged", p2_open && tree_hashes(a) == hashes_a);
        const std::string a_name = narrow(a.wstring());
        const std::vector<PhotoRef> photos_a = w->catalog()->photos();
        const std::optional<PhotoRecord> r2a = record(P2);
        std::optional<size_t> previews_seen;   // B's previews\ when its thumbnail cache is made: after the copy, before any thumbnail
        w->on_make_thumbs = [&](const fs::path& previews) {
            if (previews != b / L"previews") return;
            size_t n = 0;
            std::error_code e;
            for (fs::directory_iterator it(previews, e), end; !e && it != end; it.increment(e)) ++n;
            previews_seen = n;
        };
        const bool saved_as = w->save_catalog_as(b);
        w->on_make_thumbs = {};
        note("saved_as", saved_as && w->catalog() && w->catalog()->dir() == b && title_ok() && w->catalog()->name() == b.stem().wstring());
        note("previews", previews_seen && *previews_seen == 0);
        const std::optional<PhotoRecord> r2b = w->edits() ? record(P2) : std::nullopt;
        note("copied", w->catalog() && w->catalog()->photos() == photos_a && r2a && r2b && snap_text(*r2a) == snap_text(*r2b) &&
                           w->status().starts_with(tr(Str::StatusSavedAs)));
        QMenu* menu = file_menu();
        QAction* line_action = menu ? menu->actions().value(0) : nullptr;
        note("menu_line", line_action && line_action->text().contains(QString::fromStdWString(b.wstring()).replace(u'&', QStringLiteral("&&"))));
        note("a_same", tree_hashes(a) == hashes_a);
        // the next edit goes to B only
        open_at(index_of(changed));
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.2; });
        w->save_catalog();
        settle(200);
        note("edit_in_b", fs::exists(b / L"edits" / (photo_key(ref_of(changed)) + ".json")) &&
                              !fs::exists(a / L"edits" / (photo_key(ref_of(changed)) + ".json")) && tree_hashes(a) == hashes_a);
        // a target that is not empty: an error box, B still open
        fs::create_directories(full, ec);
        std::ofstream(full_file, std::ios::binary) << "x\n";
        const size_t boxes = box_texts.size();
        const bool refused = !w->save_catalog_as(full);
        note("refused", refused && box_texts.size() == boxes + 1 && box_texts.back().startsWith(qtr(Str::ErrorCatalogSaveAs)) &&
                            w->catalog() && w->catalog()->dir() == b && bytes_of(full_file) == "x\n");
        // A again from Open Recent
        QMenu* recent = nullptr;
        for (QAction* act : menu ? menu->actions() : QList<QAction*>())
            if (act->menu() && act->text() == qtr(Str::MenuRecentCatalogs)) recent = act->menu();
        QAction* entry = nullptr;
        for (QAction* act : recent ? recent->actions() : QList<QAction*>())
            if (act->text() == QString::fromStdWString(a.wstring()).replace(u'&', QStringLiteral("&&"))) entry = act;
        if (entry) entry->trigger();
        note("recent_a", entry && w->catalog() && w->catalog()->dir() == a && w->catalog()->photos() == photos_a && title_ok());
        check("save_as", why.empty(), why);
    }

    // final_fixes (final review of plan 14): window on A again
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const fs::path changed = chg_dir / L"changed.ORF";
        const auto copy_p1 = [&](double more) {   // photo 1 with a Print Exposure of its own, copied (no window)
            open_at(0);
            edit("print_exposure", [more](RenderSettings& s) { s.print_exposure += more; });
            press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);
        };
        // M2: the open photo has a record but its picture did not load: a paste goes through its History, Ctrl+S keeps it
        {
            const PhotoRef g = ref_of(gone_file);
            History h(fresh(g));
            RenderSettings s = fresh(g);
            s.exposure_ev = 0.3;
            s.auto_exposure = false;   // plan 25c (P25c-R4): an exposure change sets the photo by hand
            h.commit(s, "exposure_ev", std::chrono::steady_clock::now(), false);
            w->edits()->save(record_of(h, g, 0));
            copy_p1(0.1);
            const size_t before = errors;
            click(index_of(gone_file));
            const bool failed = pump_until([&] { return errors > before; }, Clock::now() + std::chrono::seconds(20));
            press(Qt::CTRL | Qt::Key_V);
            w->save_catalog();
            settle(200);
            const std::optional<PhotoRecord> r = record(g);
            note("m2_failed_open", failed && w->photo().empty());
            note("m2_kept", r && r->steps.size() == 2 && r->position == 2 && r->steps[1].control == "paste_settings" &&
                                r->steps[0].control == "exposure_ev" && r->steps[1].lib != 0);
        }
        // M3: a paste made while the open photo decodes (auto exposure on) is metered with it
        {
            copy_p1(0.1);
            edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });   // AE meters through a film (None: 0 EV)
            press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);
            w->set_auto_exposure(true);
            click(index_of(changed));   // not waited for: the picture is not decoded when the paste comes
            press(Qt::CTRL | Qt::Key_V);
            const bool up = loaded();
            pump_until([&] { return w->history().steps() == 1 && w->history().step(0).settings.ae_ev != 0; },
                       Clock::now() + std::chrono::seconds(60));   // the metering comes after the Load
            settle(200);
            const bool one = w->history().steps() == 1;
            const RenderSettings st = one ? w->history().step(0).settings : RenderSettings{};
            note("m3_one", up && one);
            note("m3_ae_on", one && st.auto_exposure);
            note("m3_step_metered", one && st.ae_ev != 0);
            if (!(one && st.ae_ev != 0))
                why += std::format("[start ae={} ev={} step ae={} ev={} cur ev={} wait={} film=[{}] startfilm=[{}]]", w->history().start().auto_exposure,
                                   w->history().start().ae_ev, st.auto_exposure, st.ae_ev, w->settings().ae_ev, w->auto_exposure(), st.film, w->history().start().film);
            note("m3_shown", one && w->settings().ae_ev == st.ae_ev);
            w->set_auto_exposure(false);
        }
        // M4: G1 = {photo 4}, G2 = {photo 3, changed}; both undone in the grid; Develop's redo on photo 3 does not walk G2, which
        // is not the journal's next group: the changed photo stays undone, the journal where it was
        {
            copy_p1(0.1);
            click(index_of(P4.path));
            press(Qt::CTRL | Qt::Key_V);
            const LibraryGroup* g1 = w->journal()->to_undo();
            copy_p1(0.1);
            click(index_of(P3.path));
            click(index_of(changed), Qt::ControlModifier);
            press(Qt::CTRL | Qt::Key_V);
            const LibraryGroup* g2 = w->journal()->to_undo();
            note("m4_groups", g1 && g2 && w->journal()->photos_of(g2->id) && w->journal()->photos_of(g2->id)->size() == 2 && w->journal()->size() >= 2);
            w->set_mode(Mode::Grid);
            press(Qt::CTRL | Qt::Key_Z);
            press(Qt::CTRL | Qt::Key_Z);
            w->set_mode(Mode::Develop);
            const size_t changed_at_0 = record(ref_of(changed)) ? record(ref_of(changed))->position : size_t(-1);
            const size_t journal_at = w->journal()->position();
            open_at(index_of(P3.path));
            press(Qt::CTRL | Qt::Key_Y);
            const std::optional<PhotoRecord> rc = record(ref_of(changed));
            note("m4_open_redone", w->history().position() == w->history().steps());
            note("m4_others_stay", rc && rc->position == changed_at_0 && w->journal()->position() == journal_at);
        }
        // M1: the open photo's record is broken (blocked, never written): a paste skips it instead of counting it
        {
            copy_p1(0.1);
            open_at(0);
            w->edits()->flush();
            const fs::path rec = a / L"edits" / (photo_key(P3) + ".json");
            std::ofstream(rec, std::ios::binary | std::ios::trunc) << "not a record\n";
            open_at(index_of(P3.path));
            click(index_of(P4.path), Qt::ControlModifier);
            press(Qt::CTRL | Qt::Key_V);
            const LibraryGroup* gm = w->journal()->to_undo();
            note("m1_blocked", w->edits() && w->history().steps() == 0 &&
                                   w->status() == text_pasted(1, 0) + qtr(Str::StatusPasteSkipped).arg(qulonglong(1)).toStdWString() &&
                                   gm && w->journal()->photos_of(gm->id) == std::vector<PhotoRef>{P4});
        }
        check("final_fixes", why.empty(), why);
    }
    close();

    // config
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
