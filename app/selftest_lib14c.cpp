#include <QAbstractItemView>
#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDropEvent>
#include <QMimeData>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/film_store.hpp"
#include "app/folder_index.hpp"
#include "app/grid_header.hpp"
#include "app/info.hpp"
#include "app/info_panel.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/photo_filter.hpp"
#include "app/photo_sort.hpp"
#include "app/platform.hpp"
#include "app/presets.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kPhotoX = "Olympus_E-M1MarkIII_16bit_43.ORF";

// A record as text with its write count left out (every write counts it up) and, when given, another position
std::string snap_text(const PhotoRecord& r, std::optional<size_t> position = {}) {
    Json j = record_json(r);
    j.erase("rev");
    if (position) j["position"] = *position;
    return j.dump();
}

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The failed parts of one check, named
struct Why {
    std::string s;
    void operator()(const char* part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
};

// The header reader the window's folder index gets: real files read as raw::read_header after real_ms (and counted), every other path (the
// synthetic photos) fails after ghost_ms; `hold` blocks every read (at most 20 s) until it is cleared
struct SlowReader {
    std::atomic<int> real_ms{0}, ghost_ms{0};
    std::atomic<bool> hold{false};
    std::atomic<int> reads_ok{0}, calls{0};
    FolderIndex::Reader reader() {
        return [this](const fs::path& p) -> raw::RawHeader {
            ++calls;
            const auto t0 = Clock::now();
            while (hold.load() && Clock::now() - t0 < std::chrono::seconds(20)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            std::error_code ec;
            if (!fs::exists(p, ec)) {
                if (const int d = ghost_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(d));
                throw std::runtime_error("no such file");
            }
            if (const int d = real_ms.load()) std::this_thread::sleep_for(std::chrono::milliseconds(d));
            raw::RawHeader h = raw::read_header(p);
            ++reads_ok;
            return h;
        };
    }
};

// The photo's capture time in ms as the folder index makes it (the file read here, not through the window)
int64_t taken_of(const PhotoRef& p) {
    try {
        const ExifSummary x = exif_summary(raw::read_header(p.path).exif);
        IndexEntry e;
        e.taken = narrow(x.taken);
        e.subsec = narrow(x.subsec);
        return e.taken_ms();
    } catch (const std::exception&) {
        return -1;
    }
}

}  // namespace

int lib14c_measure(const Options& o);   // below

// --selftest-lib14c <CC0 folder> --data-dir <d> [--pictures <dir>] [--folder <dir> --measure] (plan 14c task 9, P14c-R0..R15): the Library of
// plan 14c end to end on the real window with Qt events. <CC0 folder> is read only. Test catalogs under the build tree:
// A = <d> (the three CC0 photos), B = <stem>-2.otaru (the three and 197 photos that have no file), D = <stem>-3.otaru (the same, a fresh
// index), C = <stem>-4.otaru (a 14b-shaped one), <stem>-app.json the window's scratch app.json, <stem>-presets.json its presets.
// Checks, in order (each named in the result line):
// - presets, presets_big, reset, collections, collections_restart, collection_deleted, folder_source_add: the list steps and groups of
//   Tasks 2 to 4 with their undo; sort (the folder index, the busy bar, a stale done of a one-photo read), sort_close, gridhead, cell_size,
//   info, layout_min, no_catalog, old_files, config.
// --pictures <dir>: the five window pictures of this --lang and --theme (presets, collections, gridhead, info, busy) instead of testing.
// Exit 0 when every check passes, else 1.
int selftest_lib14c(const Options& o) {
    if (o.measure) return lib14c_measure(o);
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-lib14c: usage error: --selftest-lib14c <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), d = parent / (stem + L"-3.otaru"), c14b = parent / (stem + L"-4.otaru"),
                   app_json = parent / (stem + L"-app.json"), presets_file = parent / (stem + L"-presets.json"),
                   ghosts = parent / (stem + L"-ghost");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC, px = cc0 / kPhotoX;
    for (const fs::path& f : {pa, pb, pc, px})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-lib14c: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& dir : {b, d, c14b})
            if (const std::string why = catalog_dir_refusal(dir, root, args); !why.empty()) {
                print_line("selftest-lib14c: data-dir refused: " + why, o.report);
                return 1;
            }
    }
    const auto tidy = [&] {
        clean_data_dir(b, root);
        clean_data_dir(d, root);
        clean_data_dir(c14b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove(presets_file, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(850);
    std::string line = "selftest-lib14c:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    const auto rec = [&](const std::string& s) { records += " " + s; };

    SlowReader slow;
    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    // what the dialogs' hooks answer
    std::wstring preset_name = L"Warm";
    bool delete_answer = false;
    std::optional<MainWindow::NewCollectionAnswer> new_answer;
    bool delete_collection_answer = true;
    int delete_asks = 0, new_asks = 0, delete_collection_asks = 0;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->presets_path = presets_file;
        n->reload_presets();
        n->show_box = [](QMessageBox&) {};
        n->show_copy_dialog = [&](CopyDialog& dlg) {
            if (QLineEdit* e = dlg.findChild<QLineEdit*>()) e->setText(QString::fromStdWString(preset_name));
            return true;
        };
        n->confirm_delete_preset = [&](const std::wstring&) {
            ++delete_asks;
            return delete_answer;
        };
        n->ask_new_collection = [&](bool) {
            ++new_asks;
            return new_answer;
        };
        n->confirm_delete_collection = [&](const std::wstring&) {
            ++delete_collection_asks;
            return delete_collection_answer;
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        n->index_reader = slow.reader();
        if (!catalog.empty() && !n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {   // closed (records flushed, a running op waited for, catalog let go), then destroyed
        slow.hold = false;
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
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(40);
    };
    const auto strip = [&] { return w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(w->mode() == Mode::Grid ? w->grid() : strip(), i, m); };
    const auto open_at = [&](size_t i) {
        click(i);
        return loaded();
    };
    const auto index_of = [&](const fs::path& p) -> size_t {
        const std::vector<PhotoRef>& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == normal_path(p)) return i;
        return size_t(-1);
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto settings_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_settings(*r) : [&] {
            RenderSettings s = app_default_settings();
            s.auto_exposure = true;  // a record the library starts is automatic (P25c-R9), as the window's fresh start
            s.grain_seed = grain_seed_of(p);
            s.marks.leak.seed = leak_seed_of(p);
            return s;
        }();
    };
    const auto meta_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_meta(*r) : PhotoMeta{};
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto text_walked = [&](bool undo, size_t photos, size_t skipped) {
        return qtr(undo ? Str::StatusUndone : Str::StatusRedone)
            .arg(qtr(photos == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(photos)))
            .arg(qulonglong(skipped))
            .toStdWString();
    };
    // a left press and release on a widget at p (logical px, the widget's), the modifiers held
    const auto press_at = [&](QWidget* wd, QPointF p, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QMouseEvent dn(QEvent::MouseButtonPress, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, m);
        QCoreApplication::sendEvent(wd, &dn);
        QMouseEvent up(QEvent::MouseButtonRelease, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, m);
        QCoreApplication::sendEvent(wd, &up);
        settle(60);
    };
    const auto row_of = [&](PresetList* list, const std::string& id) -> int {
        for (size_t i = 0; i < list->rows(); ++i)
            if (list->row_at(i).id == id) return int(i);
        return -1;
    };
    const auto click_row = [&](PresetList* list, const std::string& id) {
        const int i = row_of(list, id);
        if (i >= 0) press_at(list, list->row(size_t(i)).center());
        return i >= 0;
    };
    const auto row_name = [&](PresetList* list, const std::string& id) {
        const int i = row_of(list, id);
        return i < 0 ? std::wstring(L"<none>") : list->row_at(size_t(i)).name;
    };
    const auto coll_id = [&](const wchar_t* name) -> uint64_t {
        for (const Collection& cl : w->collections().list())
            if (cl.name == name) return cl.id;
        return 0;
    };
    const auto cid = [](uint64_t id) { return "c:" + std::to_string(id); };
    const auto start_catalog = [&](const fs::path& dir, bool create) {
        if (const std::string up = start(dir, create); !up.empty()) return up;
        if (!strip()->isVisible()) w->set_filmstrip(true);
        return std::string();
    };
    const auto ghost_list = [&](int n, std::vector<PhotoRef> head) {
        for (int i = 0; i < n; ++i) head.push_back(PhotoRef{ghosts / std::format(L"g{:03}.ARW", i), 1000u + uint64_t(i), 1700000000000 + i});
        return head;
    };
    const auto make_catalog = [&](const fs::path& dir, const std::vector<PhotoRef>& list) {
        std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos(list);
    };

    // --pictures: see pictures() at the end of this function
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString(
                (o.pictures / (L"2026-11-29_window_lib14c-" + widen(std::string(what) + "-" + tag) + L"_plan14c-task9.png")).wstring());
        };
        bool ok = true;
        const auto shot = [&](const char* what) {
            settle(300);
            const QImage img = window_image(*w, w->devicePixelRatioF());
            const bool saved = img.save(name(what));
            if (!saved) print_line(std::string("selftest-lib14c: picture ") + what + " not saved", o.report);
            ok = ok && saved;
        };
        // 12 photos: the three CC0 ones and nine without a file (for "3 of 12 photos")
        make_catalog(a, ghost_list(9, {photo_ref(pa), photo_ref(pb), photo_ref(pc)}));
        if (const std::string up = start_catalog(a, false); !up.empty()) {
            print_line("selftest-lib14c: pictures " + up, o.report);
            w.reset();
            tidy();
            return 1;
        }
        loaded();
        const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
        // marks for the filter bar: the three real photos picked, 3 stars or more, red
        for (const size_t i : {size_t(0), size_t(1), size_t(2)}) {
            open_at(i);
            press(Qt::Key_P);
            press(Qt::Key_3);
            press(Qt::Key_6);
        }
        // presets: two presets, applied to P2 and P3, Grid
        open_at(0);
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        preset_name = L"Warm";
        w->save_as_preset();
        preset_name = L"Cool";
        w->save_as_preset();
        w->set_mode(Mode::Grid);
        click(1);
        click(2, Qt::ControlModifier);
        if (!w->presets().list().empty()) click_row(w->preset_list(), w->presets().list().front().id);
        shot("presets");
        // collections: Tokyo shown (P2, P3), the cell menu over the first cell
        new_answer = MainWindow::NewCollectionAnswer{L"Tokyo", true};
        w->new_collection();
        new_answer = MainWindow::NewCollectionAnswer{L"Kyoto", false};
        w->new_collection();
        if (const uint64_t id = coll_id(L"Tokyo")) click_row(w->collection_list(), cid(id));
        settle(300);
        {
            QImage img = window_image(*w, w->devicePixelRatioF());
            QMenu* m = w->cell_menu(0);
            if (m) {
                m->ensurePolished();
                m->resize(m->sizeHint());
                const Box cb = w->grid()->cell_rect(0);
                m->render(&img, w->grid()->mapTo(w.get(), QPoint(cb.x + cb.w / 2, cb.y + cb.h / 2)) * w->devicePixelRatioF());
            }
            ok = ok && m && img.save(name("collections"));
        }
        // plan 15b task 4: the drop target - the shown collection's two photos picked, their drag held over Kyoto's row (it is highlighted), no button pressed
        if (const uint64_t id = coll_id(L"Kyoto")) {
            w->select_all();
            const std::unique_ptr<QMimeData> mime = w->drag_mime(0);
            const int row = row_of(w->collection_list(), cid(id));
            if (mime && row >= 0) {
                const QPoint at = w->collection_list()->row(size_t(row)).center().toPoint();
                QDragEnterEvent en(at, Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(w->collection_list(), &en);
                settle(300);
                const QImage img = window_image(*w, w->devicePixelRatioF());
                const fs::path file = o.pictures / (L"2026-11-30_window_collection_drop-" + widen(tag) + L"_plan15b-task4.png");
                ok = ok && en.isAccepted() && img.save(QString::fromStdWString(file.wstring()));
                QDragLeaveEvent leave;
                QCoreApplication::sendEvent(w->collection_list(), &leave);
            } else {
                ok = false;
            }
        }
        // gridhead: Picked, 3 stars or more and Red on, the sort box open, "3 of 12 photos"
        w->show_catalog_photos();
        settle(300);
        {
            PhotoFilter f;
            f.flags = {Flag::Pick};
            f.rating = 3;
            f.op = RatingOp::AtLeast;
            f.labels = {Label::Red};
            w->set_filter(f);
            pump_until([&] { return w->source().photos.size() == 3; }, Clock::now() + std::chrono::seconds(10));
            settle(300);
            QImage img = window_image(*w, w->devicePixelRatioF());
            ChoiceBox* box = w->grid_header()->sort_box();
            box->showPopup();
            settle(150);
            QWidget* pop = box->view() ? box->view()->window() : nullptr;
            if (pop && pop != w.get()) {
                QImage pimg = pop->grab().toImage();
                const QPoint at = w->grid_header()->mapTo(w.get(), box->geometry().bottomLeft());
                QPainter p(&img);
                p.drawImage(at * w->devicePixelRatioF(), pimg);
            }
            box->hidePopup();
            ok = ok && img.save(name("gridhead"));
            w->set_filter(PhotoFilter{});
            pump_until([&] { return w->source().photos.size() == 12; }, Clock::now() + std::chrono::seconds(10));
        }
        // owner H3: the grid's selection rectangle in progress, from the empty space after the last cell to the second cell
        {
            ThumbStrip* g = w->grid();
            const size_t n = w->source().photos.size();
            const Box last = g->cell_rect(n - 1), second = g->cell_rect(1);
            const QPointF from(last.x + last.w + 10, last.y + 10), to(second.x + second.w / 2.0, second.y + second.h / 2.0);
            const auto send = [&](QEvent::Type t, QPointF p) {
                QMouseEvent e(t, p, g->mapToGlobal(p), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(g, &e);
            };
            w->select_none();
            send(QEvent::MouseButtonPress, from);
            send(QEvent::MouseMove, to);
            settle(300);
            const QImage img = window_image(*w, w->devicePixelRatioF());
            ok = ok && g->banding() && img.save(QString::fromStdWString((o.pictures / (L"grid_marquee-" + widen(tag) + L".png")).wstring()));
            send(QEvent::MouseButtonRelease, to);
        }
        // info: the Library right card with P2 open
        open_at(1);
        shot("info");
        close();
        // the square and the masonry grid (owner 2026-12-29) of every CC0 photo of the folder
        {
            std::vector<PhotoRef> all;
            for (const auto& e : fs::directory_iterator(pa.parent_path()))
                if (e.path().extension() != L".json") all.push_back(photo_ref(e.path()));
            std::ranges::sort(all, {}, &PhotoRef::path);
            make_catalog(b, all);
            if (const std::string up = start_catalog(b, false); up.empty()) {
                w->show_catalog_photos();
                w->set_mode(Mode::Grid);
                w->set_grid_cell(200);
                settle(4000);
                shot("grid-square");
                w->set_grid_masonry(true);
                settle(1000);
                shot("grid-masonry");
                close();
            } else {
                ok = false;
            }
        }
        // busy: 200 photos, sorted by capture time, the bar part filled
        make_catalog(d, ghost_list(197, {photo_ref(pa), photo_ref(pb), photo_ref(pc)}));
        slow.ghost_ms = 40;
        if (const std::string up = start_catalog(d, false); up.empty()) {
            w->set_mode(Mode::Grid);
            loaded();
            const auto sm = menu_titled(*w, qtr(Str::MenuSort));
            QAction* time = action_texted(sm, qtr(Str::ActSortTime));
            if (time) time->trigger();
            const bool part = pump_until([&] { return w->strip_card()->busy_fraction() >= 0.4 || !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(30));
            const double f = w->strip_card()->busy_fraction();
            if (!(part && time && f >= 0.4 && f <= 0.9)) print_line(std::format("selftest-lib14c: busy picture: fraction {:.2f}", f), o.report);
            ok = ok && part && time && f >= 0.4 && f <= 0.9;
            shot("busy");
            close();
        } else {
            ok = false;
        }
        tidy();
        print_line(std::string("selftest-lib14c: pictures ") + (ok ? "PASS" : "FAIL"), o.report);
        return ok ? 0 : 1;
    }

    // ======== catalog A: the three CC0 photos
    if (const std::string up = start_catalog(a, true); !up.empty()) {
        print_line("selftest-lib14c: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->import_files({pa, pb, pc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    const PhotoRef refs[3] = {P1, P2, P3};

    // ---- presets
    {
        Why why;
        open_at(0);
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.5; });
        press(Qt::Key_4);
        why("no_presets_row", w->apply_preset_menu() && !w->apply_preset_menu()->actions().isEmpty() &&
                                  !w->apply_preset_menu()->actions().front()->isEnabled() &&
                                  w->apply_preset_menu()->actions().front()->text() == qtr(Str::PresetsNone));
        const size_t journal0 = w->journal()->size();
        preset_name = L"Warm";
        w->save_as_preset();
        why("saved", w->presets().list().size() == 1 && w->presets().list()[0].name == L"Warm" && w->preset_list()->rows() == 1 &&
                         w->journal()->size() == journal0 + 1 && w->journal()->to_undo() && w->journal()->to_undo()->kind == "preset_list");
        const std::string pid = w->presets().list().empty() ? std::string() : w->presets().list()[0].id;
        // photo 2 and 3: their own exposure, rating and seed
        open_at(1);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 1.0; });
        press(Qt::Key_2);
        w->edits()->flush();
        const RenderSettings s2_before = settings_of(P2), s3_before = settings_of(P3);
        click(2, Qt::ControlModifier);
        const size_t journal1 = w->journal()->size();
        why("row_click", click_row(w->preset_list(), pid));
        w->edits()->flush();
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", g && g->kind == "preset" && g->count == 2 && w->journal()->size() == journal1 + 1);
        const RenderSettings s2 = settings_of(P2), s3 = settings_of(P3);
        why("film_grain", s2.film == "kodak_portra_400" && s3.film == "kodak_portra_400" && s2.grain_rms_scale == 2.0 && s3.grain_rms_scale == 2.0);
        why("own_exposure", s2.exposure_ev == 1.0 && s3.exposure_ev == s3_before.exposure_ev);
        why("own_seed_ae", s2.grain_seed == s2_before.grain_seed && s3.grain_seed == s3_before.grain_seed &&
                               s2.auto_exposure == s2_before.auto_exposure && s3.auto_exposure == s3_before.auto_exposure &&
                               s2.ae_ev == s2_before.ae_ev && s3.ae_ev == s3_before.ae_ev);
        why("own_rating", meta_of(P2).rating == 2 && meta_of(P3).rating == 0);
        std::string after[3];
        size_t pos_after[3];
        for (int i = 0; i < 3; ++i) {
            after[i] = snap(refs[i]);
            pos_after[i] = record(refs[i]) ? record(refs[i])->position : 0;
        }
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        bool back = w->status() == text_walked(true, 2, 0);
        for (const int i : {1, 2}) {
            const std::optional<PhotoRecord> r = record(refs[i]);
            back = back && r && pos_after[i] >= 1 && snap_text(*r, pos_after[i]) == after[i] && r->position == pos_after[i] - 1;
        }
        why("undo_bytes", back);
        why("undo_film", settings_of(P2).film == s2_before.film && settings_of(P3).film == s3_before.film);
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redo_bytes", w->status() == text_walked(false, 2, 0) && snap(P2) == after[1] && snap(P3) == after[2]);
        // photo 1 onto itself: nothing changes
        w->set_mode(Mode::Loupe);
        open_at(0);
        w->select_none();
        const size_t journal2 = w->journal()->size();
        const std::string p1_before = snap(P1);
        click_row(w->preset_list(), pid);
        w->edits()->flush();
        why("self_unchanged", snap(P1) == p1_before && w->journal()->size() == journal2);
        // delete asks, a refusal keeps it, an answer removes it ("No presets" again), undo brings it back
        delete_answer = false;
        const int asks0 = delete_asks;
        w->delete_preset(pid);
        why("delete_cancel", delete_asks == asks0 + 1 && w->presets().list().size() == 1 && w->journal()->size() == journal2);
        delete_answer = true;
        w->delete_preset(pid);
        why("delete", w->presets().list().empty() && w->preset_list()->rows() == 0 && w->journal()->to_undo() &&
                          w->journal()->to_undo()->kind == "preset_list" && w->apply_preset_menu()->actions().front()->text() == qtr(Str::PresetsNone));
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        why("delete_undo", w->presets().list().size() == 1 && w->presets().list()[0].id == pid);
        // Update with Current Settings: the row's menu has it first; the open photo's settings go over the preset (same id, name, place), one library
        // step; a second one with the same settings makes no step; library undo gives the old settings back, redo the new ones
        {
            const QMenu* pm = w->preset_menu(pid);
            why("update_menu_first", pm && !pm->actions().isEmpty() && pm->actions().front()->text() == qtr(Str::PresetUpdate));
            w->set_mode(Mode::Loupe);
            open_at(0);
            edit("film", [](RenderSettings& s) { s.film = "kodak_ektar_100"; });
            w->edits()->flush();
            const std::string old_json = w->presets().list()[0].settings_json;
            // the delete undone just above is a redo-able group: a new step drops it, so the journal's size may not grow; its top group's number does
            const auto top_id = [&] { return w->journal()->to_undo() ? w->journal()->to_undo()->id : uint64_t(0); };
            const uint64_t top_u = top_id();
            w->update_preset(pid);
            const Preset after = w->presets().list().empty() ? Preset{} : w->presets().list()[0];
            why("update", after.id == pid && after.name == L"Warm" && after.settings_json != old_json &&
                              w->presets().source_of(after).film == "kodak_ektar_100" && top_id() != top_u &&
                              w->journal()->to_undo() && w->journal()->to_undo()->kind == "preset_list" &&
                              list_step_op(w->journal()->to_undo()->extra) == "update");
            const uint64_t top_after = top_id();
            w->update_preset(pid);
            why("update_same_no_step", top_id() == top_after && w->presets().list()[0].settings_json == after.settings_json);
            w->set_mode(Mode::Grid);
            press(Qt::CTRL | Qt::Key_Z);
            why("update_undo", w->presets().list().size() == 1 && w->presets().list()[0].settings_json == old_json);
            press(Qt::CTRL | Qt::Key_Y);
            why("update_redo", w->presets().list().size() == 1 && w->presets().list()[0].settings_json == after.settings_json);
        }
        // owner 2026-12-25: a row dragged above another moves it and applies nothing; stars and a memo from the row's menu; each one step, undone and redone
        {
            preset_name = L"Cool";
            w->set_mode(Mode::Loupe);
            open_at(0);
            w->save_as_preset();
            PresetList* list = w->preset_list();
            const auto order = [&] {
                std::wstring names;
                for (size_t i = 0; i < list->rows(); ++i) names += list->row_at(i).name + L"|";
                return names;
            };
            const auto top = [&] { return w->journal()->to_undo() ? list_step_op(w->journal()->to_undo()->extra) : std::string(); };
            const auto mouse = [&](QEvent::Type t, QPointF at, Qt::MouseButtons held) {
                QMouseEvent e(t, at, list->mapToGlobal(at), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
                QCoreApplication::sendEvent(list, &e);
            };
            const auto drag = [&](QPointF from, QPointF to) {
                mouse(QEvent::MouseButtonPress, from, Qt::LeftButton);
                for (int i = 1; i <= 4; ++i) mouse(QEvent::MouseMove, from + (to - from) * i / 4.0, Qt::LeftButton);
                mouse(QEvent::MouseButtonRelease, to, Qt::NoButton);
                settle(60);
            };
            const std::string cool = w->presets().list().size() == 2 ? w->presets().list()[1].id : std::string();
            why("two", !cool.empty() && order() == L"Warm|Cool|");
            if (!cool.empty()) {
                const std::string p1 = snap(P1);
                drag(list->row(1).center(), list->row(1).center() + QPointF(0, 1));   // too short for a drag, and the photo has these settings: nothing
                why("click_still", order() == L"Warm|Cool|" && top() == "new");
                drag(list->row(1).center(), list->row(1).center() - QPointF(0, 12));   // dropped at its own place
                why("own_place", order() == L"Warm|Cool|" && top() == "new");
                drag(list->row(1).center(), list->row(0).topLeft() + QPointF(20, 2));
                w->edits()->flush();
                why("drag", order() == L"Cool|Warm|" && top() == "move" && snap(P1) == p1 && w->apply_preset_menu()->actions().front()->text() == QStringLiteral("Cool"));
                w->set_mode(Mode::Grid);
                press(Qt::CTRL | Qt::Key_Z);
                why("drag_undo", order() == L"Warm|Cool|");
                press(Qt::CTRL | Qt::Key_Y);
                why("drag_redo", order() == L"Cool|Warm|");
                QMenu* menu = w->preset_menu(cool);
                QMenu* stars = nullptr;
                QAction* note = nullptr;
                for (QAction* a : menu->actions()) {
                    if (a->text() == qtr(Str::MenuSetRating)) stars = a->menu();
                    if (a->text() == qtr(Str::PresetNote)) note = a;
                }
                why("menu", stars && stars->actions().size() == 6 && stars->actions()[0]->isChecked() && note);
                if (stars && note && stars->actions().size() == 6) {
                    stars->actions()[4]->trigger();
                    why("stars", list->row_at(0).rating == 4 && top() == "rating");
                    w->ask_preset_note = [](const std::wstring&, const std::wstring&) { return std::optional<std::wstring>(); };
                    note->trigger();
                    why("note_cancel", list->row_at(0).note.empty() && top() == "rating");
                    w->ask_preset_note = [](const std::wstring& name, const std::wstring&) { return std::optional<std::wstring>(name + L" <b>night</b>\nneon"); };
                    note->trigger();
                    why("note", list->row_at(0).note == L"Cool <b>night</b>\nneon" && top() == "note" && w->preset_menu(cool)->actions()[2]->menu()->actions()[4]->isChecked());
                    list->grab().save(QString::fromStdWString((parent / (stem + L"-presets-rows.png")).wstring()));
                    press(Qt::CTRL | Qt::Key_Z);
                    press(Qt::CTRL | Qt::Key_Z);
                    why("marks_undo", list->row_at(0).note.empty() && list->row_at(0).rating == 0);
                    press(Qt::CTRL | Qt::Key_Y);
                    press(Qt::CTRL | Qt::Key_Y);
                    why("marks_redo", list->row_at(0).rating == 4 && PresetStore(presets_file).list() == w->presets().list());
                }
                w->delete_preset(cool);
            }
            preset_name = L"Warm";
        }
        check("presets", why.s.empty(), why.s);
    }

    // ---- reset: the grid's selection of photos 2 and 3, Photo > Reset Settings; a section's up-arrow on the open photo; the more menu
    {
        Why why;
        w->set_mode(Mode::Loupe);
        open_at(1);
        click(2, Qt::ControlModifier);
        w->edits()->flush();
        const RenderSettings d0 = app_default_settings();
        const auto defaults_but_seed = [&](const PhotoRef& p) {
            RenderSettings s = settings_of(p), e = d0;
            e.grain_seed = s.grain_seed;
            e.marks.leak.seed = s.marks.leak.seed;
            e.auto_exposure = s.auto_exposure;
            e.ae_ev = s.ae_ev;
            return s == e;
        };
        why("not_default", !defaults_but_seed(P2));
        const int stars2 = meta_of(P2).rating;
        const size_t journal0 = w->journal()->size();
        const uint64_t top0 = w->journal()->to_undo() ? w->journal()->to_undo()->id : 0;   // an undone group is dropped by a new one: the size may not grow
        w->action(Act::ResetSettings)->trigger();
        settle(100);
        w->edits()->flush();
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", g && g->kind == "reset" && g->count == 2 && g->id != top0 && w->journal()->size() <= journal0 + 1);
        if (g) rec(std::format("reset_group_kind={} count={} journal_delta={}", g->kind, g->count, int(w->journal()->size()) - int(journal0)));
        why("defaults", defaults_but_seed(P2) && defaults_but_seed(P3));
        why("seed_kept", settings_of(P2).grain_seed == grain_seed_of(P2) && settings_of(P3).grain_seed == grain_seed_of(P3));
        why("meta_kept", meta_of(P2).rating == stars2);
        std::string after[3];
        size_t pos_after[3];
        for (int i = 0; i < 3; ++i) {
            after[i] = snap(refs[i]);
            pos_after[i] = record(refs[i]) ? record(refs[i])->position : 0;
        }
        const RenderSettings s2_reset_before = settings_of(P2);
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        bool back = w->status() == text_walked(true, 2, 0);
        for (const int i : {1, 2}) {
            const std::optional<PhotoRecord> r = record(refs[i]);
            back = back && r && pos_after[i] >= 1 && snap_text(*r, pos_after[i]) == after[i] && r->position == pos_after[i] - 1;
        }
        why("undo_walked", back);
        why("undo_not_default", !defaults_but_seed(P2) && !(settings_of(P2) == s2_reset_before));
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        why("redo", w->status() == text_walked(false, 2, 0) && snap(P2) == after[1] && snap(P3) == after[2]);
        // a section's up-arrow: Grain on the open photo, one step "grain_reset"
        w->set_mode(Mode::Develop);
        open_at(0);
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        const size_t steps = w->history().steps();
        QWidget* btn = w->adjustments().reset_widget("grain");
        why("grain_button", btn && btn->isEnabled());
        if (btn) {
            press_at(btn, QPointF(btn->width() / 2.0, btn->height() / 2.0));
            why("grain_one_step", w->history().steps() == steps + 1 && w->history().step(w->history().steps() - 1).control == "grain_reset" &&
                                      w->settings().grain_rms_scale == d0.grain_rms_scale);
            why("grain_button_off", !btn->isEnabled());
        }
        // the more menu: the four items, Reset Settings is the Photo menu's action
        QMenu* mm = w->more_menu();
        size_t items = 0;
        bool has_reset = false;
        if (mm)
            for (QAction* act : mm->actions())
                if (!act->isSeparator()) {
                    ++items;
                    has_reset = has_reset || act == w->action(Act::ResetSettings);
                }
        why("more_menu", mm && items == 4 && has_reset);
        check("reset", why.s.empty(), why.s);
    }

    // ---- orient (plan 15c task 5, P15c-R9): three photos picked in the grid, Photo > Rotate Right: one library group of kind "orient", every turn 1, one Ctrl+Z puts all back;
    // the film thumbnails are asked for again
    {
        Why why;
        w->set_mode(Mode::Grid);
        click(0);
        click(1, Qt::ControlModifier);
        click(2, Qt::ControlModifier);
        w->edits()->flush();
        size_t thumbs = 0;
        w->on_thumb = [&](const ThumbImage&) { ++thumbs; };
        const size_t journal0 = w->journal()->size();
        const uint64_t top0 = w->journal()->to_undo() ? w->journal()->to_undo()->id : 0;
        w->action(Act::RotateRight)->trigger();
        settle(200);
        w->edits()->flush();
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", g && g->kind == "orient" && g->count == 3 && g->id != top0 && w->journal()->size() <= journal0 + 1);
        why("turned", settings_of(P1).geometry.turn == 1 && settings_of(P2).geometry.turn == 1 && settings_of(P3).geometry.turn == 1);
        why("thumbs_again", pump_until([&] { return thumbs > 0; }, Clock::now() + std::chrono::seconds(60)));
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("undo_all", settings_of(P1).geometry.turn == 0 && settings_of(P2).geometry.turn == 0 && settings_of(P3).geometry.turn == 0);
        press(Qt::CTRL | Qt::Key_Y);   // applied again: a later new group then adds one to the journal, as the tests below expect
        w->edits()->flush();
        why("redo_all", settings_of(P1).geometry.turn == 1 && settings_of(P2).geometry.turn == 1 && settings_of(P3).geometry.turn == 1);
        w->on_thumb = {};
        check("crop_library_orient", why.s.empty(), why.s);
    }

    // ---- final review F1: Rotate and Reset Crop of the open photo alone, from the Grid, are library groups too: Ctrl+Z takes the turn back (and the crop back) and
    // leaves the earlier group untouched
    {
        Why why;
        w->set_mode(Mode::Develop);
        open_at(0);
        w->set_mode(Mode::Grid);
        w->select_none();
        const int r0 = meta_of(P1).rating;
        MetaChange rate;
        rate.rating = r0 == 4 ? 5 : 4;
        w->set_meta(rate);   // an earlier library group: the open photo's rating
        w->edits()->flush();
        const uint64_t earlier = w->journal()->to_undo() ? w->journal()->to_undo()->id : 0;
        const int turn0 = settings_of(P1).geometry.turn;
        w->action(Act::RotateRight)->trigger();
        settle(200);
        w->edits()->flush();
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_photo_group", g && g->kind == "orient" && g->count == 1 && g->id != earlier);
        why("one_photo_turned", settings_of(P1).geometry.turn == (turn0 + 1) % 4);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("one_photo_undone", settings_of(P1).geometry.turn == turn0 && meta_of(P1).rating == rate.rating && w->journal()->to_undo() && w->journal()->to_undo()->id == earlier);
        press(Qt::CTRL | Qt::Key_Z);   // the earlier group goes too: the first Ctrl+Z took only the turn
        w->edits()->flush();
        why("earlier_undone_next", meta_of(P1).rating == r0);
        press(Qt::CTRL | Qt::Key_Y);
        press(Qt::CTRL | Qt::Key_Y);
        // Reset Crop from the Grid: one library group; Ctrl+Z puts the crop back
        w->action(Act::RotateRight)->trigger();
        settle(200);
        w->edits()->flush();
        const int turned = settings_of(P1).geometry.turn;
        w->action(Act::ResetCrop)->trigger();
        settle(200);
        w->edits()->flush();
        why("reset_group", w->journal()->to_undo() && w->journal()->to_undo()->kind == "orient" && settings_of(P1).geometry == Geometry{});
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("reset_undone", settings_of(P1).geometry.turn == turned);
        press(Qt::CTRL | Qt::Key_Y);   // applied again: a later new group then adds one to the journal, as the tests below expect
        w->edits()->flush();
        check("crop_library_one", why.s.empty(), why.s);
    }

    // ---- collections
    uint64_t tokyo = 0, kyoto = 0;
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        click(1);
        click(2, Qt::ControlModifier);
        const size_t journal0 = w->journal()->size();
        new_answer = MainWindow::NewCollectionAnswer{L"Tokyo", true};
        w->new_collection();
        tokyo = coll_id(L"Tokyo");
        why("new", tokyo != 0 && new_asks >= 1 && w->journal()->size() == journal0 + 1 && w->journal()->to_undo() &&
                       w->journal()->to_undo()->kind == "collection_list");
        why("row_text", row_name(w->collection_list(), cid(tokyo)).starts_with(L"Tokyo") &&
                            row_name(w->collection_list(), cid(tokyo)).ends_with(L"2"));
        why("click_row", click_row(w->collection_list(), cid(tokyo)) && w->source_collection() == tokyo && w->source().photos.size() == 2 &&
                             w->grid()->layout().count == 2 && w->filmstrip()->layout().count == 2);
        loaded();
        // the same photos again: already members, no group
        w->select_all();
        const size_t journal1 = w->journal()->size();
        w->add_to_collection(tokyo);
        why("twice_no_group", w->journal()->size() == journal1 && w->collections().find(tokyo)->photos.size() == 2);
        // photo 2 out of it
        const size_t at2 = index_of(P2.path);
        if (at2 != size_t(-1)) open_at(at2);
        w->remove_from_collection();
        why("remove", w->collections().find(tokyo)->photos.size() == 1 && w->source().photos.size() == 1 && w->journal()->to_undo() &&
                          w->journal()->to_undo()->kind == "collection" && w->journal()->size() == journal1 + 1);
        why("row_one", row_name(w->collection_list(), cid(tokyo)).ends_with(L"1"));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_remove", w->collections().find(tokyo)->photos.size() == 2 && w->source().photos.size() == 2 &&
                               row_name(w->collection_list(), cid(tokyo)).ends_with(L"2"));
        // a second collection, empty at first: photos added (a membership group), undone, the collection stays with 0
        new_answer = MainWindow::NewCollectionAnswer{L"Kyoto", false};
        w->new_collection();
        kyoto = coll_id(L"Kyoto");
        why("kyoto", kyoto != 0 && w->collections().find(kyoto)->photos.empty());
        w->select_all();
        w->add_to_collection(kyoto);
        why("kyoto_add", w->collections().find(kyoto)->photos.size() == 2 && w->journal()->to_undo()->kind == "collection");
        press(Qt::CTRL | Qt::Key_Z);
        why("kyoto_undo", w->collections().find(kyoto) && w->collections().find(kyoto)->photos.empty() &&
                              row_name(w->collection_list(), cid(kyoto)).ends_with(L"0"));
        press(Qt::CTRL | Qt::Key_Y);
        why("kyoto_redo", w->collections().find(kyoto)->photos.size() == 2);
        check("collections", why.s.empty(), why.s);
    }

    // ---- collections_restart: closed and opened again: the rows and members are back, the shown collection is not; Ctrl+Z undoes the last group
    {
        Why why;
        const size_t journal_size = w->journal()->size();
        why("closed", close());
        if (const std::string up = start_catalog(a, false); !up.empty()) {
            print_line(line + " restart: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        why("rows", w->collections().list().size() == 2 && w->collections().find(tokyo) && w->collections().find(tokyo)->photos.size() == 2 &&
                        w->collections().find(kyoto)->photos.size() == 2 && w->collection_list()->rows() >= 3);
        why("stale_source_dropped", w->source_collection() == 0);
        why("journal_kept", w->journal()->size() == journal_size && w->journal()->to_undo() && w->journal()->to_undo()->kind == "collection");
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_after_restart", w->collections().find(kyoto)->photos.empty());
        press(Qt::CTRL | Qt::Key_Y);
        why("redo_after_restart", w->collections().find(kyoto)->photos.size() == 2);
        // a catalog switch with a collection shown drops the stale "c:" source (the other catalog has no collection of that number)
        click_row(w->collection_list(), cid(tokyo));
        const bool shown = w->source_collection() == tokyo;
        make_catalog(b, ghost_list(197, {photo_ref(pa), photo_ref(pb), photo_ref(pc)}));
        why("open_other", w->open_catalog(b, false) && shown && w->source_collection() == 0 && w->collections().list().empty());
        why("row_current_cleared", row_of(w->collection_list(), cid(tokyo)) < 0);
        why("back", w->open_catalog(a, false) && w->source_collection() == 0 && w->collections().list().size() == 2);
        check("collections_restart", why.s.empty(), why.s);
    }

    // ---- collection_deleted: delete the shown collection (its step first), undo, and an undo of a membership step whose collection is gone
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        click_row(w->collection_list(), cid(tokyo));
        loaded();
        const size_t at2 = index_of(P2.path);
        if (at2 != size_t(-1)) open_at(at2);
        w->remove_from_collection();   // photo 2 out of Tokyo: a membership group on top, in photo 2's History
        why("group", w->journal()->to_undo() && w->journal()->to_undo()->kind == "collection");
        const size_t journal0 = w->journal()->size();
        delete_collection_answer = true;
        w->delete_collection(tokyo);
        why("deleted", !w->collections().find(tokyo) && w->journal()->size() == journal0 + 1 && w->journal()->to_undo() &&
                           w->journal()->to_undo()->kind == "collection_list" && delete_collection_asks == 1);
        why("source_left", w->source_collection() == 0 && w->source().photos.size() >= 3);
        // Develop: the open photo's own step is the membership group's; its collection is gone: skipped, nothing thrown
        w->set_mode(Mode::Develop);
        if (index_of(P2.path) != size_t(-1)) open_at(index_of(P2.path));
        const size_t pos = w->journal()->size();
        press(Qt::CTRL | Qt::Key_Z);
        const std::wstring st = w->status();
        why("skipped", st.starts_with(qtr(Str::StatusUndone).section(QStringLiteral("%1"), 0, 0).toStdWString()) && !w->collections().find(tokyo) && w->journal()->size() <= pos);
        rec("develop_undo_status=\"" + narrow(st) + "\"");
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);   // the delete itself
        why("delete_undo", w->collections().find(tokyo) != nullptr && w->source_collection() == 0);
        press(Qt::CTRL | Qt::Key_Y);
        why("delete_redo", !w->collections().find(tokyo));
        press(Qt::CTRL | Qt::Key_Z);
        why("restored_again", w->collections().find(tokyo) != nullptr);
        check("collection_deleted", why.s.empty(), why.s);
    }

    // ---- folder_source_add: a photo opened as a source of its own (not in the catalog), added to a collection: it is in All Photos now
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->open_photo(px);
        loaded();
        const size_t listed_before = w->catalog()->photos().size();
        const std::vector<PhotoRef> source_before = w->source().photos;
        w->select_all();
        const uint64_t id = kyoto;
        const size_t kyoto_before = w->collections().find(id)->photos.size();
        w->add_to_collection(id);
        why("in_catalog", w->catalog()->photos().size() == listed_before + 1);
        why("in_collection", w->collections().find(id)->photos.size() == kyoto_before + 1);
        why("source_unchanged", w->source().photos == source_before);
        check("folder_source_add", why.s.empty(), why.s);
        w->show_catalog_photos();
        loaded();
    }

    // ---- collection_drop (plan 15b task 4, P15b-R3): the grid's drag carries the picked photos (else the pressed one) as kPhotosMime only; dropped on a
    // collection row they are ONE membership step; Ctrl+Z takes it back; nothing new, no step; the Presets rows and the window take no such drop
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        new_answer = MainWindow::NewCollectionAnswer{L"Osaka", false};
        w->new_collection();
        const uint64_t osaka = coll_id(L"Osaka");
        why("osaka", osaka != 0 && w->collections().find(osaka)->photos.empty());
        const std::vector<PhotoRef>& src = w->source().photos;
        why("source", src.size() >= 3);
        click(0);
        click(1, Qt::ControlModifier);   // picked {0, 1}
        const auto paths_of = [](const QMimeData& m) {
            std::vector<fs::path> v;
            for (const QString& l : QString::fromUtf8(m.data(kPhotosMime)).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) v.emplace_back(l.toStdWString());
            return v;
        };
        // (a) the paths: the pure function, then the window's mime
        Selection two;
        two.click(0);
        two.toggle(1);
        why("pure_picked", drag_paths(1, two, src) == std::vector<fs::path>{src[0].path, src[1].path});
        why("pure_outside", drag_paths(2, two, src) == std::vector<fs::path>{src[2].path} && drag_paths(src.size(), two, src).empty());
        {
            const std::unique_ptr<QMimeData> m1 = w->drag_mime(1), m2 = w->drag_mime(2);
            why("mime_picked", m1 && m1->hasFormat(kPhotosMime) && !m1->hasUrls() && m1->formats().size() == 1 &&
                                   paths_of(*m1) == std::vector<fs::path>{src[0].path, src[1].path});
            why("mime_other", m2 && paths_of(*m2) == std::vector<fs::path>{src[2].path} && w->filmstrip()->selection().count() == 2);
        }
        // the grid's mouse: a plain press on a picked cell of two keeps both until the release; past the drag distance on_drag(cell) and no change of the pick;
        // a press and release only is a click that picks that cell alone
        {
            ThumbStrip* g = w->grid();
            const auto saved = g->on_drag;
            std::vector<size_t> dragged;
            g->on_drag = [&](size_t i) { dragged.push_back(i); };
            const auto send = [&](QEvent::Type t, size_t cell, QPointF shift, Qt::KeyboardModifiers m = Qt::NoModifier) {
                const Box c = g->cell_rect(cell);
                const QPointF p(c.x + c.w / 2.0 + shift.x(), c.y + c.h / 2.0 + shift.y());
                const bool down = t != QEvent::MouseButtonRelease;
                QMouseEvent e(t, p, g->mapToGlobal(p), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, down ? Qt::LeftButton : Qt::NoButton, m);
                QCoreApplication::sendEvent(g, &e);
            };
            const double reach = QApplication::startDragDistance() + 6;
            send(QEvent::MouseButtonPress, 1, {});
            why("held_pick", g->selection().count() == 2);
            send(QEvent::MouseMove, 1, {reach / 3, 0});
            why("below_distance", dragged.empty());
            send(QEvent::MouseMove, 1, {reach, 0});
            send(QEvent::MouseButtonRelease, 1, {reach, 0});
            why("drag_started", dragged == std::vector<size_t>{1} && g->selection().count() == 2 && g->selection().contains(0));
            send(QEvent::MouseButtonPress, 2, {}, Qt::ControlModifier);   // Ctrl+press picks cell 2 (three picked) at the press
            send(QEvent::MouseMove, 2, {0, reach}, Qt::ControlModifier);
            send(QEvent::MouseButtonRelease, 2, {0, reach});
            why("ctrl_drag", dragged == std::vector<size_t>{1, 2} && g->selection().count() == 3);
            click(2, Qt::ControlModifier);   // out again
            send(QEvent::MouseButtonPress, 1, {});
            send(QEvent::MouseButtonRelease, 1, {});
            why("click_picks_alone", dragged.size() == 2 && g->selection().count() == 1 && g->selection().contains(1));
            g->on_drag = saved;
            why("wired", bool(saved) && bool(g->on_band));
            // Owner H3: empty grid space. A click on it clears the selection (Ctrl or Shift keeps it); a drag from it is a rectangle that picks the cells it touches
            const auto at = [&](QEvent::Type t, QPointF p, Qt::KeyboardModifiers m = Qt::NoModifier) {
                const bool down = t != QEvent::MouseButtonRelease;
                QMouseEvent e(t, p, g->mapToGlobal(p), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, down ? Qt::LeftButton : Qt::NoButton, m);
                QCoreApplication::sendEvent(g, &e);
            };
            const auto empty_of = [&](size_t last_row_cell) {   // the point just right of that cell, in the gap-free space past the row's end
                const Box c = g->cell_rect(last_row_cell);
                return QPointF(c.x + c.w + 10, c.y + 10);
            };
            const auto centre = [&](size_t i) {
                const Box c = g->cell_rect(i);
                return QPointF(c.x + c.w / 2.0, c.y + c.h / 2.0);
            };
            const auto empty_at = [&](QPointF p) { return !cell_at(g->layout(), g->scroll(), int(std::floor(p.x())), int(std::floor(p.y()))).has_value(); };
            const size_t n = w->source().photos.size();
            const QPointF gap = empty_of(n - 1);
            why("empty_found", n >= 3 && g->layout().cols >= int(n) && empty_at(gap) && gap.x() < g->width());   // the test photos fit one row
            const auto picked = [&] { return g->selection().indices(); };
            click(0);
            click(1, Qt::ControlModifier);
            const std::vector<size_t> two = picked();
            at(QEvent::MouseButtonPress, gap, Qt::ControlModifier);
            at(QEvent::MouseButtonRelease, gap, Qt::ControlModifier);
            why("ctrl_empty_click_keeps", picked() == two);
            at(QEvent::MouseButtonPress, gap, Qt::ShiftModifier);
            at(QEvent::MouseButtonRelease, gap, Qt::ShiftModifier);
            why("shift_empty_click_keeps", picked() == two);
            at(QEvent::MouseButtonPress, gap);
            at(QEvent::MouseMove, gap + QPointF(-reach / 3, 0));
            why("small_move_is_click", !g->banding() && picked() == two);
            at(QEvent::MouseButtonRelease, gap);
            why("empty_click_clears", picked().empty() && w->filmstrip()->selection().count() == 0);
            // the cells the rectangle press..now touches, worked out from the cell rectangles
            const auto touched = [&](QPointF a, QPointF b) {
                const QRectF r = QRectF(a, b).normalized();
                std::vector<size_t> v;
                for (size_t i = 0; i < n; ++i) {
                    const Box c = g->cell_rect(i);
                    if (c.x <= r.right() && c.x + c.w >= r.left() && c.y <= r.bottom() && c.y + c.h >= r.top()) v.push_back(i);
                }
                return v;
            };
            const QPointF to1 = centre(1);
            const std::vector<size_t> want = touched(gap, to1);
            click(0);   // picked {0}: a plain rectangle replaces it, a Ctrl one adds to it
            at(QEvent::MouseButtonPress, gap);
            at(QEvent::MouseMove, to1);
            const bool drawing = g->banding();
            at(QEvent::MouseButtonRelease, to1);
            why("marquee_picks", drawing && !g->banding() && want.size() >= 2 && want.front() == 1 && picked() == want && g->selection().anchor() == std::optional<size_t>(1) &&
                                     w->filmstrip()->selection().indices() == want);
            click(0);
            at(QEvent::MouseButtonPress, gap, Qt::ControlModifier);
            at(QEvent::MouseMove, to1, Qt::ControlModifier);
            at(QEvent::MouseButtonRelease, to1, Qt::ControlModifier);
            std::vector<size_t> all = want;
            all.insert(all.begin(), 0);
            why("ctrl_marquee_adds", picked() == all);
            // the start is kept in content coordinates: one column, a window of a row and a half, the grid scrolled a row while the rectangle is out
            {
                const QSize old = g->size();
                const int cell_w = g->cell_rect(0).w;
                g->setFixedSize(cell_w + 60, int((g->cell_rect(0).h + 2 + 2) * 1.5));
                QResizeEvent re(g->size(), old);
                QCoreApplication::sendEvent(g, &re);
                const int stride = g->cell_rect(1).y - g->cell_rect(0).y;
                const QPointF start(g->cell_rect(0).x + cell_w + 6, g->cell_rect(0).y + 10);
                w->select_none();
                const bool room = g->scroll_bar()->maximum() >= stride && g->layout().cols == 1 && empty_at(start);
                at(QEvent::MouseButtonPress, start);
                at(QEvent::MouseMove, QPointF(centre(0).x(), 20));
                g->scroll_bar()->setValue(stride);   // content y 20 + stride is now under the pointer; the start is still content y 10
                const bool two_rows = picked() == std::vector<size_t>{0, 1};
                at(QEvent::MouseButtonRelease, QPointF(centre(0).x(), 20));
                why("marquee_scrolls", room && two_rows && picked() == std::vector<size_t>{0, 1});
                g->setMinimumSize(0, 0);
                g->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
                g->resize(old);
                QResizeEvent back(old, QSize(cell_w + 60, 0));
                QCoreApplication::sendEvent(g, &back);
                g->scroll_bar()->setValue(0);
            }
            // Owner H3: a drag that starts with the button already up never runs (QDrag::exec would follow the pointer until the next click)
            {
                const auto was = w->left_down;
                const size_t before = w->drags_started();
                w->left_down = [] { return false; };
                w->start_drag(1, w->grid());
                const bool none_up = w->drags_started() == before;
                int seam_calls = 0;   // the positive control: the button down, the drag path reaches the seam (it fails when drag_mime is null)
                w->drag_seam = [&] { ++seam_calls; };
                w->left_down = [] { return true; };
                w->start_drag(1, w->grid());
                w->drag_seam = nullptr;
                why("drag_button_up", none_up && bool(was) && seam_calls == 1 && w->drags_started() == before + 1);
                w->left_down = was;
            }
            click(0);
            click(1, Qt::ControlModifier);
        }
        // (b) the drop on the row
        const auto row_centre = [&](PresetList* l, const std::string& id) { return l->row(size_t(row_of(l, id))).center(); };
        const auto drop = [&](PresetList* l, const QPointF& at, const QMimeData& m) {
            QDragEnterEvent en(at.toPoint(), Qt::CopyAction, &m, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(l, &en);
            const bool wanted = en.isAccepted();
            QDropEvent d(at, Qt::CopyAction, &m, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(l, &d);
            return wanted;
        };
        const size_t journal0 = w->journal()->size();
        {
            const std::unique_ptr<QMimeData> m = w->drag_mime(0);
            why("over_row", drop(w->collection_list(), row_centre(w->collection_list(), cid(osaka)), *m));
        }
        why("dropped", w->collections().find(osaka)->photos.size() == 2 && w->journal()->size() == journal0 + 1 && w->journal()->to_undo() &&
                           w->journal()->to_undo()->kind == "collection" && w->journal()->to_undo()->count == 2);
        why("status", w->status().find(L"Osaka") != std::wstring::npos);
        press(Qt::CTRL | Qt::Key_Z);
        why("undone", w->collections().find(osaka)->photos.empty());
        press(Qt::CTRL | Qt::Key_Y);
        why("redone", w->collections().find(osaka)->photos.size() == 2);
        // (c) only photos already in it: no step
        const size_t journal1 = w->journal()->size();
        {
            const std::unique_ptr<QMimeData> m = w->drag_mime(1);
            drop(w->collection_list(), row_centre(w->collection_list(), cid(osaka)), *m);
        }
        why("again_no_step", w->journal()->size() == journal1 && w->collections().find(osaka)->photos.size() == 2);
        // one photo that is new: one step with it alone
        {
            const std::unique_ptr<QMimeData> m = w->drag_mime(2);
            drop(w->collection_list(), row_centre(w->collection_list(), cid(osaka)), *m);
        }
        why("one_new", w->collections().find(osaka)->photos.size() == 3 && w->journal()->size() == journal1 + 1 && w->journal()->to_undo()->count == 1);
        // (d) the window takes no such drop; (e) the Presets rows and a place that is no row take none
        {
            const std::unique_ptr<QMimeData> m = w->drag_mime(0);
            QDragEnterEvent en(QPoint(5, 5), Qt::CopyAction, m.get(), Qt::LeftButton, Qt::NoModifier);
            en.setAccepted(false);
            QCoreApplication::sendEvent(w.get(), &en);
            why("window_refuses", !en.isAccepted());
            why("presets_refuse", w->preset_list() && !w->preset_list()->accepts_drop && !drop(w->preset_list(), QPointF(5, 5), *m));
            const size_t journal2 = w->journal()->size();
            why("all_refuses", row_of(w->collection_list(), "all") >= 0 && !drop(w->collection_list(), row_centre(w->collection_list(), "all"), *m) &&
                                   w->journal()->size() == journal2);   // F3: the All Photos row neither lights up nor takes the drop
            why("no_row", !drop(w->collection_list(), QPointF(5, w->collection_list()->height() + 50.0), *m) && w->journal()->size() == journal2);
        }
        delete_collection_answer = true;   // no redo tail left behind: the later checks count the journal's steps
        w->delete_collection(osaka);
        why("tidy", !w->collections().find(osaka));
        check("collection_drop", why.s.empty(), why.s);
    }

    // ---- gridhead, cell_size, info, layout_min on catalog A
    {
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        w->select_none();
        w->set_filter(PhotoFilter{});
        settle(300);
        GridHeader* gh = w->grid_header();
        const size_t n = w->source().photos.size();
        why("shown", gh && gh->isVisible());
        why("count", gh->count() == grid_count_text(n, n, 0, w->filter_result(), w->filter()) &&
                         gh->count().starts_with(count_text(n)));
        click(0);
        click(1, Qt::ControlModifier);
        settle(60);
        why("selected", gh->count().find(L"2") != std::wstring::npos && gh->count().size() > count_text(n).size() + 6);
        const GridHeader::Parts pt = gh->parts();
        // Picked and the 3-star chip: the same filter as Library > Filter's menu
        press_at(gh, pt.flag[0].center());
        press_at(gh, pt.star[2].center());
        settle(300);
        QMenu* fm = menu_titled(*w, qtr(Str::MenuFilter));
        QMenu* rm = menu_titled(*w, qtr(Str::MenuFilterRating));
        QAction* picked = action_texted(fm, qtr(Str::ActFlagPick));
        QAction* three = action_texted(rm, qtr(Str::ActRating3));
        QAction* ge = action_texted(rm, qtr(Str::FilterAtLeast));
        why("filter_set", w->filter().flags == std::set<Flag>{Flag::Pick} && w->filter().rating == 3 && w->filter().op == RatingOp::AtLeast);
        why("menu_follows", picked && three && ge && picked->isChecked() && three->isChecked() && ge->isChecked());
        why("lit", gh->lit().flag[0] && gh->lit().stars == 3 && gh->lit().clear);
        why("strip_head", w->strip_card()->head().find(L"Filter") != std::wstring::npos || w->strip_card()->head().find(L"3") != std::wstring::npos);
        // the menu changes it back: the bar follows
        if (picked) picked->trigger();
        settle(100);
        why("bar_follows_menu", !gh->lit().flag[0] && w->filter().flags.empty());
        // Lock and Clear chips
        press_at(gh, gh->parts().lock.center());
        why("lock", w->filter_locked() && gh->lit().lock);
        press_at(gh, gh->parts().lock.center());
        why("unlock", !w->filter_locked());
        press_at(gh, gh->parts().clear.center());
        settle(100);
        why("clear", !w->filter().any() && !gh->lit().clear);
        // Ctrl+L toggles `enabled`
        PhotoFilter f;
        f.rating = 5;
        f.op = RatingOp::AtLeast;
        w->set_filter(f);
        settle(300);
        const bool on0 = w->filter().enabled;
        send_key(*w, Qt::CTRL | Qt::Key_L);
        settle(300);
        why("ctrl_l", on0 && !w->filter().enabled && w->filter().rating == 5 && gh->lit().clear);
        send_key(*w, Qt::CTRL | Qt::Key_L);
        settle(300);
        why("ctrl_l_on", w->filter().enabled);
        // the bar's filter survives a restart
        PhotoFilter keep;
        keep.flags = {Flag::Reject};
        w->set_filter(keep);
        settle(300);
        close();
        if (const std::string up = start_catalog(a, false); !up.empty()) {
            print_line(line + " gridhead_restart: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        w->set_mode(Mode::Grid);
        settle(300);
        why("restart", w->filter().flags == std::set<Flag>{Flag::Reject} && w->grid_header()->lit().flag[2]);
        w->set_filter(PhotoFilter{});
        settle(300);
        check("gridhead", why.s.empty(), why.s);
    }
    {   // cell_size
        Why why;
        w->set_mode(Mode::Grid);
        settle(200);
        GridHeader* gh = w->grid_header();
        const int cols0 = w->grid()->layout().cols;
        std::vector<double> gaps;
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            gaps.push_back(ms_of(now - last));
            last = now;
        });
        tick.start(10);
        const QRectF sl = gh->parts().slider;
        const auto drag_to = [&](double frac) {   // a press at the middle of the slider's groove, moves to frac of its width, a release there
            const QPointF from(sl.left() + sl.width() * 0.5, sl.center().y());
            QMouseEvent dn(QEvent::MouseButtonPress, from, gh->mapToGlobal(from), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(gh, &dn);
            QPointF at = from;
            const double target = sl.left() + 2 + (sl.width() - 4) * frac;
            for (int i = 1; i <= 30; ++i) {
                at = QPointF(from.x() + (target - from.x()) * i / 30.0, from.y());
                QMouseEvent mv(QEvent::MouseMove, at, gh->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(gh, &mv);
                settle(8);
            }
            QMouseEvent up(QEvent::MouseButtonRelease, at, gh->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(gh, &up);
            settle(100);
        };
        drag_to(0.0);
        const int small = w->grid_cell(), cols_small = w->grid()->layout().cols;
        why("to_64", small == theme::kGridCellMin && cols_small > cols0);
        why("saved_64", load_app_config(app_json).grid_cell == small);
        drag_to(1.0);
        const int big = w->grid_cell();
        why("to_256", big == theme::kGridCellMax && w->grid()->layout().cols < cols_small);
        why("saved_256", load_app_config(app_json).grid_cell == big);
        tick.stop();
        const double max_gap = gaps.empty() ? 0 : *std::max_element(gaps.begin(), gaps.end());
        why("gap", max_gap <= 100.0);
        rec(std::format("cell_drag_gap_median_ms={:.1f} cell_drag_gap_max_ms={:.1f}", median_of(gaps), max_gap));
        w->set_grid_cell(theme::kGridCell);
        check("cell_size", why.s.empty(), why.s);
    }
    {   // the masonry grid (owner 2026-12-29): its button, the cells by the pictures' shapes, Up and Down, saved, and back
        Why why;
        ThumbStrip* g = w->grid();
        const auto press = [&](size_t i) {
            GridHeader* gh = w->grid_header();
            const QPointF c = gh->parts().layout[i].center();
            QMouseEvent dn(QEvent::MouseButtonPress, c, gh->mapToGlobal(c), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(gh, &dn);
            settle(500);
        };
        press(1);
        why("on", g->masonry() && !g->layout().boxes.empty());
        why("saved", load_app_config(app_json).grid_masonry);
        const auto [a, b] = visible_cells(g->layout(), g->scroll(), g->width(), g->height());
        size_t shown = 0;
        for (size_t i = a; i < b; ++i) {
            if (g->cell(i) != ThumbStrip::Cell::Picture) continue;
            ++shown;
            const Box p = g->picture_box(i), area = g->cell_rect(i);
            why("filled", p == area);   // the picture alone
        }
        why("pictures", shown > 0);
        {   // the columns reach the bar's lane; the marks only under the pointer
            int right = 0;
            for (const Box& c : g->layout().boxes) right = std::max(right, c.x + c.w);
            why("width", g->layout().count < size_t(g->layout().cols) || g->width() - theme::kStripScrollBar - theme::kMasonryGap / 2 - right <= 1);
            const Box c = g->cell_rect(a);
            const QPointF at(c.x + c.w / 2.0, std::max(c.y, 0) + 5);
            QMouseEvent mv(QEvent::MouseMove, at, g->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            why("no_hover", !g->hovered());
            QCoreApplication::sendEvent(g, &mv);
            why("hover", g->hovered() == a);
            QEvent out(QEvent::Leave);
            QCoreApplication::sendEvent(g, &out);
            why("left", !g->hovered());
        }
        if (const auto under = cell_beside(g->layout(), w->current(), 1)) {
            w->action(Act::RowDown)->trigger();
            settle(300);
            why("down", w->current() == *under);
            w->action(Act::RowUp)->trigger();
            settle(300);
        }
        press(0);
        why("off", !g->masonry() && g->layout().boxes.empty() && !load_app_config(app_json).grid_masonry);
        check("masonry", why.s.empty(), why.s);
    }
    {   // info
        Why why;
        w->set_mode(Mode::Loupe);
        open_at(0);
        InfoPanel* ip = w->info_panel();
        why("shown", ip && ip->isVisible());
        const auto has = [&](Str label) {
            return std::any_of(ip->rows().begin(), ip->rows().end(), [&](const InfoRow& r) { return r.label == label; });
        };
        bool lens_ok = true, camera_ok = true, indexed_all = true;
        for (const PhotoRef& p : {P1, P2, P3}) {
            open_at(index_of(p.path));
            // the one-photo read: the row appears when the index has it
            pump_until([&] { return has(Str::InfoCamera); }, Clock::now() + std::chrono::seconds(20));
            std::string lens;
            try {
                lens = exif_summary(raw::read_header(p.path).exif).lens.empty() ? "" : "x";
            } catch (const std::exception&) {
            }
            lens_ok = lens_ok && (has(Str::InfoLens) == !lens.empty());
            camera_ok = camera_ok && has(Str::InfoCamera) && has(Str::InfoCaptured) == (taken_of(p) >= 0);
            indexed_all = indexed_all && has(Str::InfoFileName) && has(Str::InfoFormat) && has(Str::InfoSize) && has(Str::InfoExposure);
        }
        why("rows", camera_ok && indexed_all);
        why("lens_row", lens_ok);
        open_at(index_of(P2.path));
        w->select_none();
        const size_t journal0 = w->journal()->size();
        const InfoPanel::Parts ip_parts = ip->parts();
        press_at(ip, ip_parts.star[3].center());
        w->edits()->flush();
        why("rated_4", meta_of(P2).rating == 4 && w->history().meta().rating == 4 && w->journal()->size() == journal0 + 1 &&
                           w->journal()->to_undo() && w->journal()->to_undo()->kind == "meta");
        why("panel_follows", ip->meta().rating == 4);
        w->set_mode(Mode::Develop);
        why("develop_panel", !ip->isVisible() && w->adjustments().isVisible());
        check("info", why.s.empty(), why.s);
    }
    {   // layout_min: 1,100 x 718 in Grid mode, English and Korean
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        const Lang before = language();
        for (const Lang lang : {Lang::En, Lang::Ko}) {
            const char* tag = lang == Lang::En ? "en" : "ko";
            w->set_ui_language(lang);
            w->resize(theme::kMinWidth, theme::kMinHeight);
            settle(400);
            const QRect win(QPoint(0, 0), w->size());
            const auto rect_of = [&](QWidget* wd) { return QRect(wd->mapTo(w.get(), QPoint(0, 0)), wd->size()); };
            const QRect head = rect_of(w->grid_header()), grid = rect_of(w->grid()), strip = rect_of(w->strip_card());
            const bool shown = w->grid_header()->isVisible() && w->grid()->isVisible() && w->strip_card()->isVisible();
            const bool inside = win.contains(head) && win.contains(grid) && win.contains(strip);
            const bool apart = !head.intersects(grid) && !grid.intersects(strip) && !head.intersects(strip);
            const Box c0 = w->grid()->cell_rect(0);
            const bool row = w->grid()->layout().rows >= 1 && c0.y >= 0 && c0.y + c0.h <= w->grid()->height();
            why((std::string("middle_") + tag).c_str(), shown && inside && apart && row);
            // the left card
            QWidget* left = w->left_panel();
            const QRect lrect = rect_of(left);
            const auto section = [&](QWidget* inner) { return rect_of(inner->parentWidget()->parentWidget()); };   // the list -> its viewport -> its scroll area
            const QRect nav = rect_of(w->navigator()), presets = section(w->preset_list()), hist = section(w->history_list()),
                        colls = section(w->collection_list());
            const bool left_ok = left->isVisible() && lrect.contains(nav) && lrect.contains(presets) && lrect.contains(hist) && lrect.contains(colls) &&
                                 hist.height() >= 120 && colls.height() >= 1 && presets.height() >= 1 && nav.height() > 0 && !nav.intersects(presets) &&
                                 !presets.intersects(hist) && !hist.intersects(colls);
            why((std::string("left_") + tag).c_str(), left_ok);
            rec(std::format("layout_{}_nav_h={} presets_h={} history_h={} collections_h={} grid_rows={}", tag, nav.height(), presets.height(), hist.height(),
                            colls.height(), w->grid()->layout().rows));
        }
        w->set_ui_language(before);
        check("layout_min", why.s.empty(), why.s);
    }
    {   // presets_split (owner 2026-12-14): the line between the Presets and the History is a handle; events are sent to the grip, no OS input
        Why why;
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        loaded();
        w->resize(theme::kMinWidth, theme::kMinHeight + 160);
        settle(400);
        constexpr int kRow = theme::kRowHeight;
        SplitGrip* grip = w->presets_grip();
        const auto rect_of = [&](QWidget* wd) { return QRect(wd->mapTo(w.get(), QPoint(0, 0)), wd->size()); };
        const auto section = [&](QWidget* inner) { return rect_of(inner->parentWidget()->parentWidget()); };   // the list -> its viewport -> its scroll area
        const auto presets = [&] { return section(w->preset_list()); };
        const auto hist = [&] { return section(w->history_list()); };
        const auto colls = [&] { return section(w->collection_list()); };
        const auto on_disk = [&] { return load_app_config(app_json).presets_height; };
        // the grip's events: dy is the mouse's travel down from where the press was. The grip itself moves while the section grows, so the mouse's place is
        // kept in screen coordinates from the press (a hover or a press takes a new origin), as a real mouse that stays where it is
        int origin_y = 0;
        const auto send = [&](QEvent::Type t, int dy, Qt::MouseButtons buttons) {
            if (t == QEvent::MouseButtonPress || (t == QEvent::MouseMove && buttons == Qt::NoButton)) origin_y = grip->mapToGlobal(QPoint(10, SplitGrip::kGripReach)).y();
            const QPointF global(grip->mapToGlobal(QPoint(10, 0)).x(), origin_y + dy);
            QMouseEvent ev(t, QPointF(grip->mapFromGlobal(global.toPoint())), global, t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, Qt::NoModifier);
            QCoreApplication::sendEvent(grip, &ev);
        };
        const auto drag_to = [&](int dy) { send(QEvent::MouseMove, dy, Qt::LeftButton); };
        const QRect nav0 = rect_of(w->navigator());
        const int h0 = presets().height();
        const QRect hist0 = hist(), colls0 = colls();
        why("grip_there", grip && grip->isVisible() && grip->height() == 1 + 2 * SplitGrip::kGripReach && w->presets_height() == 0);
        // the line sits right under the Presets section, the grab zone centred on it
        const int line_y = grip->mapTo(w.get(), QPoint(0, SplitGrip::kGripReach)).y();
        why("grip_on_line", line_y >= presets().bottom() + 1 && line_y <= presets().bottom() + 1 + 8 && grip->width() == presets().width());
        // hover: the split cursor in the zone; a click without a move changes nothing (layout, config)
        send(QEvent::MouseMove, 0, Qt::NoButton);
        why("cursor", grip->cursor().shape() == Qt::SplitVCursor);
        send(QEvent::MouseButtonPress, 0, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, 0, Qt::NoButton);
        settle(100);
        why("click_still", presets().height() == h0 && hist() == hist0 && colls() == colls0 && rect_of(w->navigator()) == nav0 && w->presets_height() == 0 &&
                               on_disk() == 0);
        // drag down: pixel by pixel while the History keeps its minimum
        const int room = hist0.height() - 120;
        const int k = std::min(3 * kRow, room - 1);
        why("room", k >= 1);
        send(QEvent::MouseButtonPress, 0, Qt::LeftButton);
        bool follows = true;
        for (const int dy : {1, 2, 3, 7, k}) {
            if (dy > k) continue;
            drag_to(dy);
            follows = follows && presets().height() == h0 + dy && hist().height() == hist0.height() - dy;
        }
        why("follows_pixel", follows);
        why("others_stay", rect_of(w->navigator()) == nav0 && colls().height() == colls0.height() && grip->mapTo(w.get(), QPoint(0, SplitGrip::kGripReach)).y() == line_y + k);
        send(QEvent::MouseButtonRelease, k, Qt::NoButton);
        settle(100);
        why("release_stays", presets().height() == h0 + k && w->presets_height() == h0 + k && on_disk() == h0 + k);
        // up: down to one row and no further; then back down to the same place is not dead (the next move asks again from the press)
        send(QEvent::MouseButtonPress, 0, Qt::LeftButton);
        drag_to(-5000);
        why("min_one_row", presets().height() == kRow && hist().height() >= 120);
        drag_to(-5000 - 40);
        why("min_stops", presets().height() == kRow);
        drag_to(-kRow);   // from h0 + k: one row less than now
        why("back_from_limit", presets().height() == h0 + k - kRow);
        // down: as far as the card gives, the History keeping kHistoryMin, nothing jumps
        drag_to(5000);
        const int far_h = presets().height();
        why("max_stops", far_h > h0 + k && hist().height() >= 120 && hist().height() <= 120 + kRow && colls().height() >= 1);
        drag_to(5000 + 60);
        why("max_no_jump", presets().height() == far_h && hist().height() >= 120);
        drag_to(0);
        why("back_from_far", presets().height() == h0 + k && hist().height() == hist0.height() - k);
        send(QEvent::MouseButtonRelease, 0, Qt::NoButton);
        settle(100);
        why("released_again", w->presets_height() == h0 + k && on_disk() == h0 + k);
        // folded: no cursor, no drag
        QWidget* scroll = w->preset_list()->parentWidget()->parentWidget();
        scroll->hide();
        settle(100);
        send(QEvent::MouseMove, 0, Qt::NoButton);
        const int hist_folded = hist().height();
        send(QEvent::MouseButtonPress, 0, Qt::LeftButton);
        drag_to(30);
        send(QEvent::MouseButtonRelease, 30, Qt::NoButton);
        why("folded_nothing", grip->cursor().shape() != Qt::SplitVCursor && hist().height() == hist_folded && w->presets_height() == h0 + k && on_disk() == h0 + k);
        scroll->show();
        settle(100);
        // not an undo step; a start with the saved value shows it, 0 is the rows again
        why("not_undo", w->journal()->to_undo() == nullptr || w->journal()->to_undo()->kind != "presets_height");
        w->set_presets_height(h0 + kRow);
        settle(100);
        why("set_value", presets().height() == h0 + kRow);
        w->set_presets_height(0);
        settle(100);
        why("auto_again", presets().height() == h0 && w->presets_height() == 0);
        check("presets_split", why.s.empty(), why.s);
    }
    close();

    // ---- catalog B: 200 photos (the three and 197 without a file): a bigger preset apply, the folder index and the sort
    {
        Why why;
        make_catalog(b, ghost_list(197, {photo_ref(pa), photo_ref(pb), photo_ref(pc)}));
        slow.hold = true;   // the first one-photo read of the Info section and every other read wait until released
        if (const std::string up = start_catalog(b, false); !up.empty()) {
            print_line(line + " B: " + up, o.report);
            tidy();
            return 1;
        }
        w->set_mode(Mode::Loupe);
        w->set_filmstrip(true);
        slow.hold = false;   // the Info read of the first photo runs through; wait for it and let its done post
        pump_until([&] { return slow.reads_ok.load() >= 1; }, Clock::now() + std::chrono::seconds(20));
        const std::vector<PhotoRef> base = w->source().photos;
        why("two_hundred", base.size() == 200 && w->catalog()->photos().size() == 200);
        // the stale done: P1's read finished and posted; the sort's want starts before that done is processed (nothing pumped since)
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        slow.hold = true;
        QMenu* sm = menu_titled(*w, qtr(Str::MenuSort));
        QAction* time = action_texted(sm, qtr(Str::ActSortTime));
        QAction* desc = action_texted(sm, qtr(Str::ActSortDesc));
        QAction* asc = action_texted(sm, qtr(Str::ActSortAsc));
        QAction* name = action_texted(sm, qtr(Str::ActSortName));
        why("sort_menu", sm && time && desc && asc && name);
        if (!(time && desc && asc && name)) {
            check("sort", false, "menu");
        } else {
            w->select_none();
            time->trigger();   // set_sort: the readers are held; the one-photo read's done is queued already
            const bool bar = w->strip_card()->busy() && w->strip_card()->busy_text().find(L'%') != std::wstring::npos;
            why("bar_on", bar);
            settle(150);   // the stale done is processed now
            why("bar_after_stale_done", w->strip_card()->busy() && w->source().photos == base);
            // an edit key while it reads is refused: the rating stays, the status says Reading
            const QString prefix = qtr(Str::WorkReading).section(QStringLiteral("%1"), 0, 0);
            const PhotoMeta before = meta_of(w->source().photos[w->current()]);
            const size_t journal0 = w->journal()->size();
            w->set_status(L"");
            press(Qt::Key_5);
            why("refused", QString::fromStdWString(w->status()).startsWith(prefix) && w->journal()->size() == journal0 &&
                               meta_of(w->source().photos[w->current()]) == before);
            // other refused inputs: Ctrl+Z, Import
            slow.hold = false;
            const bool done = pump_until([&] { return !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(60));
            why("bar_off", done);
            // the order: the CC0 photos by their capture time, the ones without a time last in the source's own order
            const auto expected = [&](SortSpec spec) {
                return sorted_photos(base, spec, [](const PhotoRef& p) { return taken_of(p); });
            };
            const std::vector<PhotoRef> up = expected({SortKey::Time, false});
            why("time_order", w->source().photos == up);
            std::string times;
            for (const PhotoRef& p : {P1, P2, P3}) times += (times.empty() ? "" : ",") + std::to_string(taken_of(p));
            rec("cc0_taken_ms=[" + times + "]");
            // the shard is on disk, view.json says time
            std::error_code ec;
            const fs::path lib = w->catalog()->library_dir();
            why("index_on_disk", fs::is_directory(lib / L"index", ec) && fs::exists(lib / L"view.json", ec) &&
                                     bytes_of(lib / L"view.json").find("time") != std::string::npos);
            rec(std::format("index_shard_bytes={}", [&] {
                uintmax_t sum = 0;
                for (const auto& e : fs::directory_iterator(lib / L"index", ec)) sum += e.is_regular_file(ec) ? e.file_size(ec) : 0;
                return sum;
            }()));
            // open photo, selection and scroll survive a change of the direction
            w->set_mode(Mode::Grid);
            open_at(index_of(P2.path));
            click(index_of(P3.path), Qt::ControlModifier);
            w->grid()->scroll_bar()->setValue(std::min(w->grid()->scroll_bar()->maximum(), 40));
            const fs::path open_before = w->source().photos[w->current()].path;
            std::set<fs::path> picked_before;
            for (const size_t i : w->filmstrip()->selection().indices()) picked_before.insert(w->source().photos[i].path);
            const int scroll_before = w->grid()->scroll_bar()->value();
            desc->trigger();
            settle(300);
            const std::vector<PhotoRef> down = expected({SortKey::Time, true});
            std::set<fs::path> picked_after;
            for (const size_t i : w->filmstrip()->selection().indices()) picked_after.insert(w->source().photos[i].path);
            why("descending", w->source().photos == down && w->source().photos != up);
            why("last_both", w->source().photos.size() == 200 && w->source().photos.back() == up.back());
            why("survives", w->source().photos[w->current()].path == open_before && picked_after == picked_before && !picked_before.empty());   // the scroll goes to 0 here: the open photo (row 0) is scrolled into view, as set_current does
            rec(std::format("survive_open={} survive_pick={}/{} survive_scroll={}->{}", w->source().photos[w->current()].path == open_before,
                            picked_after.size(), picked_before.size(), scroll_before, w->grid()->scroll_bar()->value()));
            // another source and back: the sort is the source's own (view.json)
            w->open_photo(px);
            loaded();
            const bool other_name = w->grid_header()->sort_box()->currentIndex() == 0;
            w->show_catalog_photos();
            loaded();
            settle(200);
            why("source_memory", other_name && w->grid_header()->sort_box()->currentIndex() == 1 && w->source().photos == down);
            asc->trigger();
            settle(200);
            why("ascending_again", w->source().photos == up);
            name->trigger();
            settle(200);
            why("name_back", w->source().photos == base);
            time->trigger();
            settle(200);
            check("sort", why.s.empty(), why.s);
        }
        // presets_big: 200 photos selected, the preset applied on the worker: busy, "Applying" on the bar, every input refused, all 200 changed, undo
        {
            Why big;
            w->set_mode(Mode::Develop);
            open_at(0);
            edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
            edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
            preset_name = L"Big";
            w->save_as_preset();
            const std::string pid = w->presets().list().empty() ? std::string() : w->presets().list().back().id;
            big("preset_saved", !pid.empty());
            w->set_mode(Mode::Grid);
            w->set_filter(PhotoFilter{});
            settle(200);
            w->select_all();
            big("all_picked", w->filmstrip()->selection().count() == 200);
            const std::vector<PhotoRef> all_refs = w->source().photos;
            const size_t journal0 = w->journal()->size();
            size_t paints = 0;
            Filter counter;
            counter.f = [&](QEvent* e) {
                if (e->type() == QEvent::Paint) ++paints;
                return false;
            };
            w->grid()->installEventFilter(&counter);
            const Clock::time_point t0 = Clock::now();
            if (const int i = row_of(w->preset_list(), pid); i >= 0) {   // the press without pumping: the op has not ended
                const QPointF p = w->preset_list()->row(size_t(i)).center();
                QMouseEvent dn(QEvent::MouseButtonPress, p, w->preset_list()->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(w->preset_list(), &dn);
                QMouseEvent up(QEvent::MouseButtonRelease, p, w->preset_list()->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(w->preset_list(), &up);
            }
            big("busy", w->library_busy() && w->strip_card()->busy());
            const QString applying = qtr(Str::WorkPreset).section(QStringLiteral("%1"), 0, 0);
            big("bar_says_applying", QString::fromStdWString(w->strip_card()->busy_text()).startsWith(applying) && !applying.isEmpty());
            w->set_status(L"");
            send_key(*w, Qt::Key_5);
            big("key_refused", w->status().starts_with(L"Busy:") && w->library_busy());
            const bool ended = pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
            const double op_ms = ms_of(Clock::now() - t0);
            w->grid()->removeEventFilter(&counter);
            big("op_ended", ended && !w->strip_card()->busy());
            big("repainted", paints > 0 || op_ms < 100);
            w->edits()->flush();
            bool changed = true;
            std::vector<std::string> after(all_refs.size());
            for (size_t i = 0; i < all_refs.size(); ++i) {
                changed = changed && settings_of(all_refs[i]).film == "kodak_portra_400" && settings_of(all_refs[i]).grain_rms_scale == 2.0;
                after[i] = snap(all_refs[i]);
            }
            big("all_changed", changed);
            const LibraryGroup* g = w->journal()->to_undo();
            big("one_group", g && g->kind == "preset" && g->count >= 199 && w->journal()->size() == journal0 + 1);
            send_key(*w, Qt::CTRL | Qt::Key_Z);
            big("undo_busy", w->library_busy() && w->strip_card()->busy());
            pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
            w->edits()->flush();
            bool back = true;
            for (size_t i = 0; i < all_refs.size() && back; ++i) back = all_refs[i].path == P1.path || settings_of(all_refs[i]).film != "kodak_portra_400";
            big("undo_all", back);
            press(Qt::CTRL | Qt::Key_Y);
            pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
            w->edits()->flush();
            bool again = true;
            for (size_t i = 0; i < all_refs.size() && again; ++i) again = snap(all_refs[i]) == after[i];
            big("redo_bytes", again);
            rec(std::format("presets_big_op_ms={:.0f} strip_paints={}", op_ms, paints));
            check("presets_big", big.s.empty(), big.s);
        }
        close();
    }

    // ---- sort_close: a fresh 200-photo source with a slow reader: the window closed during the read ends cleanly, the shard has what was read
    {
        Why sc;
        make_catalog(d, ghost_list(197, {photo_ref(pa), photo_ref(pb), photo_ref(pc)}));
        slow.ghost_ms = 20;
        slow.reads_ok = 0;
        if (const std::string up = start_catalog(d, false); !up.empty()) {
            print_line(line + " sort_close: " + up, o.report);
            tidy();
            return 1;
        }
        w->set_mode(Mode::Grid);
        loaded();
        QAction* time = action_texted(menu_titled(*w, qtr(Str::MenuSort)), qtr(Str::ActSortTime));
        if (time) time->trigger();
        settle(400);
        sc("reading", time && w->strip_card()->busy());
        const Clock::time_point t0 = Clock::now();
        const bool closed = close();
        const double close_ms = ms_of(Clock::now() - t0);
        sc("closed", closed && close_ms < 10000);
        size_t entries = 0;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(d / L"library" / L"index", ec)) {
            const std::string text = bytes_of(e.path());
            for (size_t at = 0; (at = text.find("\"s\":", at)) != std::string::npos; ++at) ++entries;
        }
        sc("shard_has_reads", entries == size_t(slow.reads_ok.load()));
        rec(std::format("sort_close_close_ms={:.0f} reads_ok={} shard_entries={}", close_ms, slow.reads_ok.load(), entries));
        slow.ghost_ms = 0;
        check("sort_close", sc.s.empty(), sc.s);
    }

    // ---- no_catalog: a window without a catalog: rating, preset, reset and Add to Collection say "No catalog" and change nothing (14b M4)
    {
        Why nc;
        if (const std::string up = start(fs::path(), false); !up.empty()) {
            print_line(line + " no_catalog: " + up, o.report);
            tidy();
            return 1;
        }
        w->open_photo(px);
        loaded();
        w->set_status(L"");
        press(Qt::Key_4);
        nc("rating", w->status_is(Str::InfoNoCatalog) && w->history().meta().rating == 0);
        w->set_status(L"");
        w->apply_preset("0000000000000000");
        nc("preset", w->status_is(Str::InfoNoCatalog));
        w->set_status(L"");
        w->reset_settings();
        nc("reset", w->status_is(Str::InfoNoCatalog));
        w->set_status(L"");
        const int asks0 = new_asks;
        new_answer = MainWindow::NewCollectionAnswer{L"None", false};
        w->new_collection();
        nc("new_collection", w->status_is(Str::InfoNoCatalog) && new_asks == asks0 && w->collections().list().empty());
        w->set_status(L"");
        w->add_to_collection(1);
        nc("add", w->collections().list().empty());
        nc("journal_empty", w->journal()->size() == 0 && w->history().steps() == 0);
        close();
        check("no_catalog", nc.s.empty(), nc.s);
    }

    // ---- old_files: a 14b-shaped catalog (no collections.json, view.json, index\) opens with every file as it was, and writes only what the user does
    {
        Why of;
        make_catalog(c14b, {photo_ref(pa), photo_ref(pb), photo_ref(pc)});
        const auto files = [&] {
            std::map<std::wstring, QByteArray> m = file_hashes(c14b);
            std::erase_if(m, [](const auto& e) { return e.first.starts_with(L"previews") || e.first.find(L"catalog.lock") != std::wstring::npos; });
            return m;
        };
        const auto before = files();
        of("had_files", !before.empty());
        if (const std::string up = start_catalog(c14b, false); !up.empty()) {
            print_line(line + " old_files: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        w->set_mode(Mode::Grid);
        settle(600);
        const auto opened = files();
        std::error_code ec;
        {   // opening shows the Info section of the first photo: its one-photo header read writes library\index\ (Task 7); nothing else may change
            auto minus_index = opened;
            std::erase_if(minus_index, [](const auto& e) { return e.first.starts_with((std::wstring(L"library") + kSlash + L"index" + kSlash)); });
            of("open_unchanged", minus_index == before);
        }
        for (const auto& [k, v] : opened) {   // printed
            const auto it = before.find(k);
            if (it == before.end()) rec("old_open_new=" + narrow(k));
            else if (it->second != v) rec("old_open_changed=" + narrow(k));
        }
        rec(std::format("old_exists coll={} view={} index={}", fs::exists(c14b / L"collections.json", ec), fs::exists(c14b / L"library" / L"view.json", ec), fs::exists(c14b / L"library" / L"index", ec)));
        of("no_new_files", !fs::exists(c14b / L"collections.json", ec) && !fs::exists(c14b / L"library" / L"view.json", ec));
        QAction* time = action_texted(menu_titled(*w, qtr(Str::MenuSort)), qtr(Str::ActSortTime));
        if (time) time->trigger();
        pump_until([&] { return !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(60));
        settle(300);
        of("sort_writes_view", fs::exists(c14b / L"library" / L"view.json", ec) &&
                                   !fs::exists(c14b / L"collections.json", ec));
        const auto now = files();
        std::string changed;
        for (const auto& [k, v] : now) {
            const auto it = before.find(k);
            if (it == before.end()) {
                if (!k.starts_with((std::wstring(L"library") + kSlash + L"view.json")) && !k.starts_with((std::wstring(L"library") + kSlash + L"index" + kSlash))) changed += " +" + narrow(k);
            } else if (it->second != v) {
                changed += " ~" + narrow(k);
            }
        }
        for (const auto& [k, v] : before)
            if (!now.contains(k)) changed += " -" + narrow(k);
        of("only_the_users_writes", changed.empty());
        if (!changed.empty()) rec("old_files_unexpected=[" + changed + "]");
        close();
        check("old_files", of.s.empty(), of.s);
    }

    // ---- config: the user's app.json, edits\, thumbs, Documents\OTARU untouched; the CC0 folder the same
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same, std::format("user={},cc0={}", user, cc0_same));
    }
    tidy();
    print_line(line + records + (errors == 0 ? "" : std::format(" load_errors={}", errors)) + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app

namespace otaru::app {

// --selftest-lib14c <CC0 folder> --folder <dir> --measure --data-dir <d> (plan 14c task 9, M7b3b-3; Step 4): the Library of plan 14c measured on <dir>, the
// owner's folder of photos (read only: it is listed and its photos' headers are read, nothing is written there; the index, collections, previews and the
// synthetic journal groups go into the test catalog <d>). Phases, each printed as key=value, judged by the exit code against the limits of the plan:
// - sort: the first capture-time sort (the headers read, the bar's updates >= 1, the UI thread's longest gap <= 100 ms, peak working set <= 4,096 MiB),
//   the same with the index shards deleted (warm file cache), the index on disk, the second open's sort (the shard read from disk + the window's own
//   toggle <= 200 ms, the sort function alone < 50 ms);
// - ops: every photo selected, Apply Preset, Reset Settings and their undo and redo on the worker (the UI thread's longest gap <= 100 ms);
// - collection: Add to Collection of every photo and its undo (op time, collections.json);
// - cell: the cell size dragged 112 -> 64 (the UI thread's longest gap <= 100 ms);
// - steps: 100 groups of mixed kinds in the journal: steps.json and library\steps\ sizes; prune: the thumbnail cache pruned with 12,000 synthetic files.
int lib14c_measure(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty() || o.folder.empty()) {
        print_line("selftest-lib14c: usage error: --selftest-lib14c <CC0 folder> --folder <dir> --measure --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), folder = normal_path(o.folder);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), presets_file = parent / (stem + L"-presets.json");
    const auto tidy = [&] {
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove(presets_file, ec);
    };
    tidy();
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        print_line("selftest-lib14c: not a folder: " + u8(folder), o.report);
        return 1;
    }
    const auto folder_before = listing(folder);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(1700);
    std::string line = "selftest-lib14c: measure", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    const auto rec = [&](const std::string& s) { records += " " + s; };
    std::vector<FrameTimes> seen;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    std::wstring preset_name = L"Meas";
    std::optional<MainWindow::NewCollectionAnswer> new_answer;
    const auto start = [&](bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->presets_path = presets_file;
        n->reload_presets();
        n->show_box = [](QMessageBox&) {};
        n->show_copy_dialog = [&](CopyDialog& dlg) {
            if (QLineEdit* e = dlg.findChild<QLineEdit*>()) e->setText(QString::fromStdWString(preset_name));
            return true;
        };
        n->ask_new_collection = [&](bool) { return new_answer; };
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
    const auto text = [](double v) { return std::format("{:.1f}", v); };
    const auto dir_bytes = [&](const fs::path& dir) {
        uintmax_t sum = 0;
        std::error_code e;
        for (const auto& it : fs::recursive_directory_iterator(dir, e))
            if (it.is_regular_file(e)) sum += it.file_size(e);
        return sum;
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };

    if (const std::string up = start(true); !up.empty()) {
        print_line("selftest-lib14c: measure " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    // the UI thread's gap, from the last reset on (a 10 ms timer, as the film measure's)
    double gap = 0;
    Clock::time_point last = Clock::now();
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QObject::connect(&tick, &QTimer::timeout, [&] {
        const Clock::time_point now = Clock::now();
        gap = std::max(gap, ms_of(now - last));
        last = now;
    });
    tick.start(10);
    const auto reset_gap = [&] {
        gap = 0;
        last = Clock::now();
    };

    // ---- the folder as the catalog's list
    w->set_filmstrip(true);
    w->import_folder(folder);
    const size_t n = w->source().photos.size();
    check("listed", n >= 300, std::to_string(n));
    if (n < 300) {
        tick.stop();
        close();
        print_line(line, o.report);
        tidy();
        return 1;
    }
    loaded();
    w->set_mode(Mode::Grid);
    w->select_none();
    settle(800);
    const std::vector<PhotoRef> base = w->source().photos;
    rec(std::format("photos={}", n));
    const auto sort_action = [&](Str what) { return action_texted(menu_titled(*w, qtr(Str::MenuSort)), qtr(what)); };
    // ---- sort: the first one (the shards are read); the bar's updates are the distinct values it showed while it read
    const auto sort_time = [&](const char* tag) {
        std::set<int> bar_values;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            if (w->strip_card()->busy()) bar_values.insert(int(w->strip_card()->busy_fraction() * 100));
        });
        poll.start(15);
        settle(200);
        reset_gap();
        const Clock::time_point t0 = Clock::now();
        sort_action(Str::ActSortTime)->trigger();
        const bool started = w->strip_card()->busy();
        const bool ended = pump_until([&] { return !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(900));
        const double read_ms = ms_of(Clock::now() - t0);
        const double g = gap;
        poll.stop();
        settle(300);
        const double ws = peak_working_set_mib();
        check((std::string(tag) + "_bar").c_str(), started && ended && bar_values.size() >= 1, std::to_string(bar_values.size()));
        check((std::string(tag) + "_gap").c_str(), g <= 100.0, text(g));
        check((std::string(tag) + "_ws").c_str(), ws > 0 && ws <= 4096.0, text(ws));
        rec(std::format("{}_read_ms={:.0f} {}_bar_updates={} {}_ui_gap_ms={:.1f} {}_peak_ws_mib={:.1f}", tag, read_ms, tag, bar_values.size(), tag, g, tag, ws));
    };
    sort_time("sort_first_cold");
    const fs::path index_dir = w->catalog()->index_dir();
    rec(std::format("index_bytes={} index_files={}", dir_bytes(index_dir), [&] {
        size_t count = 0;
        std::error_code e;
        for (const auto& it : fs::directory_iterator(index_dir, e)) count += it.is_regular_file(e);
        return count;
    }()));
    // the second sort's pieces: the shard read from the disk and the sort function alone, then the window's toggle
    {
        FolderIndex idx(index_dir);
        const Clock::time_point t0 = Clock::now();
        size_t known = 0;
        for (const PhotoRef& p : base) known += idx.get(p).has_value();
        const double load_ms = ms_of(Clock::now() - t0);
        size_t with_time = 0;
        for (const PhotoRef& p : base) {
            const std::optional<IndexEntry> e = idx.get(p);
            with_time += e && e->taken_ms() >= 0;
        }
        const Clock::time_point t1 = Clock::now();
        const std::vector<PhotoRef> sorted = sorted_photos(base, {SortKey::Time, false}, [&](const PhotoRef& p) {
            const std::optional<IndexEntry> e = idx.get(p);
            return e ? e->taken_ms() : int64_t(-1);
        });
        const double fn_ms = ms_of(Clock::now() - t1);
        check("index_complete", known == base.size(), std::format("{}/{}", known, base.size()));
        check("sort_fn", fn_ms < 50.0, text(fn_ms));
        rec(std::format("shard_load_ms={:.1f} sort_fn_ms={:.2f} photos_with_time={} sorted_n={}", load_ms, fn_ms, with_time, sorted.size()));
        sort_action(Str::ActSortName)->trigger();
        settle(300);
        reset_gap();
        const Clock::time_point t2 = Clock::now();
        sort_action(Str::ActSortTime)->trigger();
        const double toggle_ms = ms_of(Clock::now() - t2);
        const double toggle_gap = gap;
        settle(300);
        check("second_open_sort", load_ms + toggle_ms <= 200.0, text(load_ms + toggle_ms));
        check("toggle_gap", toggle_gap <= 100.0, text(toggle_gap));
        rec(std::format("sort_toggle_ms={:.1f} sort_toggle_ui_gap_ms={:.1f} second_open_sort_ms={:.1f}", toggle_ms, toggle_gap, load_ms + toggle_ms));
    }
    // the same with the shards deleted (the files are in the file cache now: warm)
    sort_action(Str::ActSortName)->trigger();
    settle(300);
    tick.stop();
    close();
    {
        std::error_code e;
        fs::remove_all(index_dir, e);   // the test catalog's own folder
    }
    if (const std::string up = start(false); !up.empty()) {
        print_line(line + records + " warm: " + up, o.report);
        tidy();
        return 1;
    }
    w->set_filmstrip(true);
    loaded();
    w->set_mode(Mode::Grid);
    tick.start(10);
    sort_time("sort_first_warm");

    // ---- ops: every photo selected: Apply Preset, Reset Settings, undo, redo
    w->set_mode(Mode::Develop);
    w->show_index(0);
    loaded();
    edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
    edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
    w->save_as_preset();
    const std::string pid = w->presets().list().empty() ? std::string() : w->presets().list().back().id;
    check("preset_saved", !pid.empty());
    w->set_mode(Mode::Grid);
    w->select_all();
    const auto timed_op = [&](const char* name, bool want_busy, const std::function<void()>& submit) {
        reset_gap();
        const Clock::time_point t0 = Clock::now();
        submit();
        const double submit_ms = ms_of(Clock::now() - t0);
        const bool busy = w->library_busy();
        const bool ended = pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(300));
        const double worker_ms = ms_of(Clock::now() - t0);
        settle(100);
        const double ui_gap = gap;
        check(name, (busy || !want_busy) && ended && ui_gap <= 100.0, std::format("busy={},ended={},gap={:.1f}", busy, ended, ui_gap));
        rec(std::format("{}_worker_ms={:.0f} {}_submit_ms={:.1f} {}_ui_gap_ms={:.1f}", name, worker_ms, name, submit_ms, name, ui_gap));
    };
    const auto key = [&](QKeyCombination k) { send_key(*w, k); };
    timed_op("preset_apply", true, [&] {
        PresetList* list = w->preset_list();
        for (size_t i = 0; i < list->rows(); ++i)
            if (list->row_at(i).id == pid) {
                const QPointF p = list->row(i).center();
                QMouseEvent dn(QEvent::MouseButtonPress, p, list->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(list, &dn);
                QMouseEvent up(QEvent::MouseButtonRelease, p, list->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(list, &up);
                break;   // the rows are made anew
            }
    });
    timed_op("preset_undo", true, [&] { key(Qt::CTRL | Qt::Key_Z); });
    timed_op("preset_redo", true, [&] { key(Qt::CTRL | Qt::Key_Y); });
    timed_op("reset_apply", true, [&] { w->action(Act::ResetSettings)->trigger(); });
    timed_op("reset_undo", true, [&] { key(Qt::CTRL | Qt::Key_Z); });
    timed_op("reset_redo", true, [&] { key(Qt::CTRL | Qt::Key_Y); });

    // ---- collection: Add to Collection of every photo and its undo
    new_answer = MainWindow::NewCollectionAnswer{L"All", false};
    w->new_collection();
    uint64_t cid = 0;
    for (const Collection& c : w->collections().list())
        if (c.name == L"All") cid = c.id;
    check("collection_made", cid != 0);
    w->select_all();
    {
        reset_gap();
        const Clock::time_point t0 = Clock::now();
        w->add_to_collection(cid);
        const double add_ms = ms_of(Clock::now() - t0);
        const double g = gap;
        settle(100);
        std::error_code e;
        const auto bytes = fs::file_size(w->catalog()->collections_file(), e);
        check("collection_add", cid != 0 && w->collections().find(cid) && w->collections().find(cid)->photos.size() == n && g <= 100.0, text(g));
        rec(std::format("collection_add_ms={:.1f} collection_add_ui_gap_ms={:.1f} collections_json_bytes={}", add_ms, g, bytes));
    }
    timed_op("collection_undo", false, [&] { key(Qt::CTRL | Qt::Key_Z); });
    timed_op("collection_redo", false, [&] { key(Qt::CTRL | Qt::Key_Y); });

    // ---- cell: 112 -> 64 over every photo
    {
        w->set_grid_cell(theme::kGridCell);
        settle(500);
        GridHeader* gh = w->grid_header();
        const QRectF sl = gh->parts().slider;
        reset_gap();
        const QPointF from(sl.left() + sl.width() * 0.5, sl.center().y());
        QMouseEvent dn(QEvent::MouseButtonPress, from, gh->mapToGlobal(from), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(gh, &dn);
        QPointF at = from;
        for (int i = 1; i <= 30; ++i) {
            at = QPointF(from.x() + (sl.left() + 2 - from.x()) * i / 30.0, from.y());
            QMouseEvent mv(QEvent::MouseMove, at, gh->mapToGlobal(at), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(gh, &mv);
            settle(8);
        }
        QMouseEvent up(QEvent::MouseButtonRelease, at, gh->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(gh, &up);
        settle(500);
        const double g = gap;
        check("cell_drag", w->grid_cell() == theme::kGridCellMin && g <= 100.0, std::format("cell={},gap={:.1f}", w->grid_cell(), g));
        // the masonry grid over every photo: switched on, then scrolled from the top to the end
        w->set_grid_cell(theme::kGridCell);
        settle(500);
        reset_gap();
        w->set_grid_masonry(true);
        settle(1500);
        const double on = gap;
        reset_gap();
        QScrollBar* bar = w->grid()->scroll_bar();
        for (int i = 0; i <= 120; ++i) {
            bar->setValue(int(int64_t(bar->maximum()) * i / 120));
            settle(8);
        }
        settle(500);
        check("masonry_scroll", on <= 100.0 && gap <= 100.0, std::format("on={:.1f},scroll={:.1f}", on, double(gap)));
        rec(std::format("masonry_on_ui_gap_ms={:.1f} masonry_scroll_ui_gap_ms={:.1f}", on, double(gap)));
        w->set_grid_masonry(false);
        rec(std::format("cell_drag_ui_gap_ms={:.1f} cell_cols={}", g, w->grid()->layout().cols));
    }

    // ---- steps: 100 groups of mixed kinds in the journal
    {
        const fs::path lib = w->catalog()->library_dir();
        const char* kinds[] = {"meta", "paste", "preset", "reset", "collection", "collection_list", "preset_list"};
        const Clock::time_point t0 = Clock::now();
        size_t added = 0;
        for (size_t i = 0; i < 100; ++i) {
            const std::string kind = kinds[i % std::size(kinds)];
            const bool no_photos = kind.ends_with("_list");
            std::vector<PhotoRef> photos;
            if (!no_photos)
                for (size_t k = 0; k < 500 && k < base.size(); ++k) photos.push_back(base[(i * 37 + k) % base.size()]);
            const std::string x = kind == "collection" ? R"({"c":1,"op":"add"})" : no_photos ? R"({"op":"new","index":0})" : std::string();
            const uint64_t id = w->journal()->reserve_id();
            w->journal()->add(id, kind, std::move(photos), x);
            ++added;
        }
        const double ms = ms_of(Clock::now() - t0);
        std::error_code e;
        rec(std::format("steps_groups={} steps_add_ms_total={:.0f} steps_json_bytes={} steps_dir_bytes={} journal_size={}", added, ms,
                        fs::file_size(lib / L"steps.json", e), dir_bytes(lib / L"steps"), w->journal()->size()));
    }
    // ---- prune: the thumbnail cache pruned with 12,000 synthetic files (32 KiB each, over 300 MiB)
    {
        const fs::path dir = w->catalog()->previews_dir() / L"prune_probe";
        std::error_code e;
        fs::create_directories(dir, e);
        const std::string blob(32 * 1024, 'x');
        for (int i = 0; i < 12000; ++i) {
            std::ofstream out(dir / std::format(L"p{:05}.jpg", i), std::ios::binary);
            out.write(blob.data(), std::streamsize(blob.size()));
        }
        const uint64_t before = dir_bytes(dir);
        const Clock::time_point t0 = Clock::now();
        const uint64_t kept = prune_cache(dir, false, 300ull << 20, ".jpg");
        const double ms = ms_of(Clock::now() - t0);
        rec(std::format("prune_12000_ms={:.0f} prune_bytes_before={} prune_bytes_after={} prune_returned={}", ms, before, dir_bytes(dir), kept));
        fs::remove_all(dir, e);
    }
    {
        const double ws = peak_working_set_mib();
        check("working_set", ws > 0 && ws <= 4096.0, text(ws));
        rec(std::format("peak_ws_mib={:.1f}", ws));
    }
    tick.stop();
    close();
    check("config", config_stamp() == stamp_before);
    check("folder_untouched", listing(folder) == folder_before);
    tidy();
    print_line(line + records + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
