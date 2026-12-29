#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QUrl>

#include <algorithm>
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
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/photo_filter.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"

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

// The mean luma of a picture's pixels (0..255)
double luma_of(const QImage& img) {
    if (img.isNull()) return -1;
    double sum = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            const QRgb c = img.pixel(x, y);
            sum += 0.2126 * qRed(c) + 0.7152 * qGreen(c) + 0.0722 * qBlue(c);
        }
    return sum / std::max<double>(1.0, double(img.width()) * img.height());
}

}  // namespace

// --selftest-rating <CC0 folder> --data-dir <d> (plan 14b task 8, P14b-R7..R13, R16): rating, flag and color label as undoable library
// steps, the filter and the library worker, end to end on the real window with Qt events. <CC0 folder> is read only: three (and a
// fourth) of its photos are listed in the test catalog A = <d>; B = <stem>-2.otaru holds 200 photos (the three, and 197 that have
// no file: a synthetic source for the worker); <stem>-app.json is the window's scratch app.json. Checks, in order:
// - keys: click photo 1, 4 = rating 4 (the strip's footer, the info line's right end, a History row "Rating"), P = pick, X = reject
//   (the picture dimmed), U = none, 7 = yellow, 7 again = none, 0 = rating 0, the Photo > Set Color Label > Purple menu entry; a digit
//   typed in a value box goes to the box, not to the rating;
// - select: Ctrl+click photos 2 and 3, 5: all three 5 stars as ONE library group of kind "meta", the open photo's record included;
// - undo: Ctrl+Z in the grid takes all three back (record JSON bit for bit), Ctrl+Y brings 5 back (to the byte); Develop: Ctrl+Z on
//   the open photo undoes the group on all photos, Ctrl+Y redoes; a photo changed after the group is skipped ("1 skipped"); after a
//   restart (close, reopen) Ctrl+Z still undoes a group;
// - same_value: 5 again on photos that have 5: "unchanged", no step, no journal group;
// - paste_keeps: pasting photo 1's settings onto photo 2 leaves its rating, flag and label;
// - filter: Library > Filter > Rating >= 4 shows the rated photos in the strip and the grid, "2 of 3 photos", the arrows go over that
//   list only, the open photo that stops matching stays until another is opened, Ctrl+L turns the filter off and on with its conditions
//   kept, Lock Filter carries it to another source, a source's filter is remembered after the catalog is closed and opened again,
//   a selection of two photos survives a filter rebuild, "No photos match the filter" and its Clear button;
// - old_record: a hand-made version 8 record opens and stays as it was after open and close; after one rating it is version 9;
// - busy_big (catalog B): 200 photos, all selected, 3: the bar is on, every input that changes a record (Auto Exposure, Import, Open Folder,
//   a drop, a rating key, Ctrl+Z) is refused with "Busy" and changes nothing, the op ends, all 200 have 3 stars (one group); Ctrl+Z,
//   Ctrl+Y bit for bit; a close while an op runs waits for it and the records are complete;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; the CC0 folder the same.
// Exit 0 when every check passes, else 1.
int selftest_rating(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-rating: usage error: --selftest-rating <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), app_json = parent / (stem + L"-app.json"),
                   ghosts = parent / (stem + L"-ghost");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC, px = cc0 / kPhotoX;
    for (const fs::path& f : {pa, pb, pc, px})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-rating: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(b, root, args); !why.empty()) {
            print_line("selftest-rating: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(600);
    std::string line = "selftest-rating:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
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
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(strip(), i, m); };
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
    const auto ref_of = [&](const fs::path& p) {
        for (const PhotoRef& r : w->catalog()->photos())
            if (r.path == normal_path(p)) return r;
        return PhotoRef{};
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto meta_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_meta(*r) : PhotoMeta{};
    };
    const auto rating_of = [&](const PhotoRef& p) { return meta_of(p).rating; };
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
    const auto cell_ready = [&](ThumbStrip* s, size_t i) {
        return pump_until([&] { return s->cell(i) == ThumbStrip::Cell::Picture; }, Clock::now() + std::chrono::seconds(30));
    };
    // The marks worker has read the photo's info (the footer of its cell is drawn)
    const auto marks_known = [&](const PhotoRef& p) {
        return pump_until([&] { return w->edited_marks() && w->edited_marks()->meta(photo_key(p)).has_value(); },
                          Clock::now() + std::chrono::seconds(20));
    };
    // Cell i's footer and picture square as drawn (device px)
    double dpr = 1.0;
    const auto footer_image = [&](ThumbStrip* s, size_t i) {
        return window_image(*w, dpr).copy(device_box(s, footer_box(s->cell_rect(i)), dpr));
    };
    const auto picture_image = [&](ThumbStrip* s, size_t i) {
        const Box c = s->cell_rect(i);
        return window_image(*w, dpr).copy(device_box(s, {c.x, c.y, c.w, c.w}, dpr));
    };

    // ---- W1: a new catalog A with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-rating: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    dpr = w->devicePixelRatioF();
    if (!strip()->isVisible()) w->set_filmstrip(true);
    w->import_files({pa, pb, pc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    cell_ready(strip(), 0);

    // --pictures <dir>: the window pictures (plan 14b task 8, step 5), no checks: rating (stars, label dots, flags, a rejected photo dimmed,
    // the info line's right end), filter (the Filter menu open, "2 of 3 photos") and busy (the "Busy" info line and the bar over 200 photos)
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString(
                (o.pictures / (L"2026-11-28_window_lib14b-" + widen(std::string(what) + "-" + tag) + L"_plan14b-task8.png")).wstring());
        };
        std::optional<NavImage> frame;
        const auto settled = [&] {   // the photo's cards and canvas are final, then a canvas copy
            const bool cards = pump_until([&] { return w->cards_complete(); }, Clock::now() + std::chrono::seconds(120));
            settle(300);
            frame.reset();
            w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
            return cards && pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10));
        };
        bool ok = true;
        open_at(0);
        press(Qt::Key_4);
        press(Qt::Key_P);
        press(Qt::Key_6);
        open_at(1);
        press(Qt::Key_2);
        press(Qt::Key_X);
        press(Qt::Key_9);
        open_at(2);
        press(Qt::Key_5);
        press(Qt::Key_7);
        open_at(0);
        for (const size_t i : {size_t(0), size_t(1), size_t(2)}) cell_ready(strip(), i);
        marks_known(P3);
        ok = ok && settled() && window_image(*w, dpr, &*frame).save(name("rating"));
        // the Filter menu open over a filtered list
        QMenu* fm = menu_titled(*w, qtr(Str::MenuFilter));
        QMenu* rm = menu_titled(*w, qtr(Str::MenuFilterRating));
        QAction* ge = action_texted(rm, qtr(Str::FilterAtLeast));
        QAction* four = action_texted(rm, qtr(Str::ActRating4));
        if (fm && rm && ge && four) {
            ge->trigger();
            four->trigger();
            pump_until([&] { return w->source().photos.size() == 2; }, Clock::now() + std::chrono::seconds(10));
            settle(300);
            QMenu* lm = qobject_cast<QMenu*>(fm->parent());
            QAction* bar_act = nullptr;
            for (QAction* act : w->menuBar()->actions())
                if (lm && act->menu() == lm) bar_act = act;
            ok = ok && lm && bar_act && settled();
            if (ok) {
                QImage img = window_image(*w, dpr, &*frame);
                lm->ensurePolished();
                lm->resize(lm->sizeHint());
                fm->ensurePolished();
                fm->resize(fm->sizeHint());
                const QPoint at = w->menuBar()->mapTo(w.get(), w->menuBar()->actionGeometry(bar_act).bottomLeft());
                lm->render(&img, at);
                fm->render(&img, at + QPoint(lm->width(), lm->actionGeometry(fm->menuAction()).top()));
                ok = img.save(name("filter"));
            }
            w->set_filter(PhotoFilter{});
        } else {
            ok = false;
        }
        close();
        // 3,000 photos on the worker (long enough to catch the bar part-filled): the Busy line and the bar
        {
            std::unique_ptr<Catalog> c = Catalog::open(b, true);
            std::vector<PhotoRef> list{photo_ref(pa), photo_ref(pb), photo_ref(pc)};
            for (int i = 0; i < 2997; ++i) list.push_back(PhotoRef{ghosts / std::format(L"g{:04}.ARW", i), 1000u + uint64_t(i), 1700000000000 + i});
            c->add_photos(list);
        }
        if (const std::string up = start(b, false); up.empty()) {
            dpr = w->devicePixelRatioF();
            if (!strip()->isVisible()) w->set_filmstrip(true);
            loaded();
            ok = ok && settled();   // the canvas copy before the op: the picture shows the open photo
            w->select_all();
            send_key(*w, Qt::Key_3);
            // the bar between 20 % and 80 % (the busy timer repaints it every 100 ms), then the refused key: "Busy: n / 3000 photos"
            const bool part = pump_until([&] { return !w->library_busy() || w->strip_card()->busy_fraction() >= 0.2; }, Clock::now() + std::chrono::seconds(30));
            send_key(*w, Qt::Key_5);
            const double f = w->strip_card()->busy_fraction();
            ok = ok && part && w->library_busy() && f >= 0.2 && f <= 0.8 && window_image(*w, dpr, &*frame).save(name("busy"));
            if (!ok) print_line(std::format("selftest-rating: busy picture: bar fraction {:.2f}, busy {}", f, w->library_busy()), o.report);
            close();
        } else {
            ok = false;
        }
        tidy();
        print_line(std::string("selftest-rating: pictures ") + (ok ? "PASS" : "FAIL"), o.report);
        return ok ? 0 : 1;
    }

    // keys
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        marks_known(P1);
        const QImage footer0 = footer_image(strip(), 0);
        const double luma0 = luma_of(picture_image(strip(), 0));
        press(Qt::Key_4);
        marks_known(P1);
        note("rating", w->history().meta().rating == 4 && w->history().steps() == 1 && rating_of(P1) == 4);
        note("info_line", w->info_line()->meta() && w->info_line()->meta()->rating == 4);
        note("history_row", w->history_list()->rows() == 2 && w->history_list()->text(1).starts_with(L"Rating"));
        note("footer_stars", footer_image(strip(), 0) != footer0);   // T6: the stars appear under the rated photo's cell
        press(Qt::Key_P);
        note("pick", w->history().meta().flag == Flag::Pick && w->history().meta().rating == 4);
        const double luma_pick = luma_of(picture_image(strip(), 0));
        press(Qt::Key_X);
        note("reject", w->history().meta().flag == Flag::Reject);
        const double luma_reject = luma_of(picture_image(strip(), 0));
        note("dimmed", luma_reject < luma_pick * 0.85);
        press(Qt::Key_U);
        note("none", w->history().meta().flag == Flag::None);
        note("undimmed", std::abs(luma_of(picture_image(strip(), 0)) - luma0) <= luma0 * 0.05 + 1);
        press(Qt::Key_7);
        note("yellow", w->history().meta().label == Label::Yellow);
        const auto beside_picture = [&] {   // the strip: just left of the picture, in the label's frame
            const Box b = strip()->picture_box(0);
            const QRect at = device_box(strip(), {b.x - 2, b.y + b.h / 2, 1, 1}, dpr);
            return QColor(window_image(*w, dpr).pixel(at.center()));
        };
        const QColor framed = beside_picture();
        note("label_frame", framed.red() > 180 && framed.green() > 140 && framed.blue() < 120);
        press(Qt::Key_7);
        note("label_toggle", w->history().meta().label == Label::None);
        note("label_frame_gone", beside_picture().red() < 120);
        press(Qt::Key_0);
        note("zero", w->history().meta().rating == 0 && rating_of(P1) == 0);
        QMenu* set_label = menu_titled(*w, qtr(Str::MenuSetLabel));
        QAction* purple = action_texted(set_label, qtr(Str::ActLabelPurple));
        if (purple) purple->trigger();
        settle(40);
        note("menu_purple", purple && w->history().meta().label == Label::Purple);
        // a digit typed in a value box is the box's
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
            ed->clear();
            const int rating_before = w->history().meta().rating;
            const size_t steps_before = w->history().steps();
            QKeyEvent over(QEvent::ShortcutOverride, Qt::Key_3, Qt::NoModifier, QStringLiteral("3"));
            over.ignore();
            QCoreApplication::sendEvent(ed, &over);
            if (over.isAccepted()) {
                QKeyEvent down(QEvent::KeyPress, Qt::Key_3, Qt::NoModifier, QStringLiteral("3"));
                QCoreApplication::sendEvent(ed, &down);
            } else {
                send_key(*w, Qt::Key_3);
            }
            note("digit_to_box", ed->text() == QStringLiteral("3") && w->history().meta().rating == rating_before &&
                                     w->history().steps() == steps_before);
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(ed, &esc);
            if (row->editor()) {
                QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(row->editor(), &ret);
            }
            settle(40);
        }
        check("keys", why.empty(), why);
    }

    // select, undo
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        press(Qt::Key_0);   // the baseline: P1 with a 0 rating
        press(Qt::Key_7);
        press(Qt::Key_7);
        const size_t journal_before = w->journal()->size();
        const PhotoRef refs[3] = {P1, P2, P3};
        const PhotoMeta base1 = meta_of(P1);
        click(1, Qt::ControlModifier);
        click(2, Qt::ControlModifier);
        const size_t steps_before = w->history().steps();
        press(Qt::Key_5);
        marks_known(P2);
        const LibraryGroup* g = w->journal()->to_undo();
        const std::optional<std::vector<PhotoRef>> members = g ? w->journal()->photos_of(g->id) : std::nullopt;
        note("one_group", g && g->kind == "meta" && g->count == 3 && w->journal()->size() == journal_before + 1 && members &&
                              members->size() == 3);
        note("five", rating_of(P1) == 5 && rating_of(P2) == 5 && rating_of(P3) == 5);
        note("open_in", g && w->history().steps() == steps_before + 1 && w->history().step(w->history().steps() - 1).lib == g->id &&
                            w->history().meta().rating == 5);
        note("status", w->status() == meta_status_text(MetaChange{5, std::nullopt, std::nullopt}, false, 3, 0, 0));
        std::string after[3];
        size_t pos_after[3];
        for (int i = 0; i < 3; ++i) {
            after[i] = snap(refs[i]);
            pos_after[i] = record(refs[i]) ? record(refs[i])->position : 0;
        }
        // Ctrl+Z in the grid: every record back one position, bit for bit; the metas back
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        bool back = w->status() == text_walked(true, 3, 0);
        for (int i = 0; i < 3; ++i) {
            const std::optional<PhotoRecord> r = record(refs[i]);
            back = back && r && pos_after[i] >= 1 && snap_text(*r, pos_after[i]) == after[i] && r->position == pos_after[i] - 1;
        }
        note("undo_bytes", back);
        note("undo_meta", meta_of(P1) == base1 && meta_of(P2) == PhotoMeta{} && meta_of(P3) == PhotoMeta{});
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        bool again = w->status() == text_walked(false, 3, 0);
        for (int i = 0; i < 3; ++i) again = again && snap(refs[i]) == after[i];
        note("redo_bytes", again);
        // Develop: the open photo's Ctrl+Z undoes the group for every photo
        w->set_mode(Mode::Develop);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        note("develop_undo", w->status() == text_walked(true, 3, 0) && rating_of(P2) == 0 && rating_of(P3) == 0 &&
                                 w->history().meta().rating == base1.rating);
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        bool redo_all = w->status() == text_walked(false, 3, 0);
        for (int i = 0; i < 3; ++i) redo_all = redo_all && snap(refs[i]) == after[i];
        note("develop_redo", redo_all);
        // a photo changed after the group is skipped
        open_at(2);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.3; });
        w->edits()->flush();
        const std::string p3_changed = snap(P3);
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        note("skip_undo", w->status() == text_walked(true, 2, 1) && snap(P3) == p3_changed && rating_of(P1) == base1.rating &&
                              rating_of(P2) == 0);
        press(Qt::CTRL | Qt::Key_Y);
        w->edits()->flush();
        note("skip_redo", w->status() == text_walked(false, 2, 1) && snap(P3) == p3_changed && rating_of(P1) == 5 &&
                              rating_of(P2) == 5);
        w->set_mode(Mode::Develop);
        check("select_undo", why.empty(), why);
    }

    // restart: a group made, the window closed and opened again, Ctrl+Z undoes it
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        w->select_all();
        press(Qt::Key_2);
        w->edits()->flush();
        const PhotoRef refs[3] = {P1, P2, P3};
        std::string after[3];
        size_t pos_after[3];
        for (int i = 0; i < 3; ++i) {
            after[i] = snap(refs[i]);
            pos_after[i] = record(refs[i]) ? record(refs[i])->position : 0;
        }
        note("two", rating_of(P1) == 2 && rating_of(P2) == 2 && rating_of(P3) == 2);
        const size_t journal_size = w->journal()->size();
        note("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            print_line(line + " restart: " + up, o.report);
            tidy();
            return 1;
        }
        dpr = w->devicePixelRatioF();
        if (!strip()->isVisible()) w->set_filmstrip(true);
        loaded();
        note("journal_kept", w->journal()->size() == journal_size && w->journal()->to_undo() &&
                                 w->journal()->to_undo()->kind == "meta");
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        bool back = w->status() == text_walked(true, 3, 0);
        for (int i = 0; i < 3; ++i) {
            const std::optional<PhotoRecord> r = record(refs[i]);
            back = back && r && pos_after[i] >= 1 && snap_text(*r, pos_after[i]) == after[i] && r->position == pos_after[i] - 1;
        }
        note("undo_after_restart", back && rating_of(P1) == 5 && rating_of(P2) == 5);
        w->set_mode(Mode::Develop);
        check("restart", why.empty(), why);
    }

    // same_value
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(0);
        w->select_all();
        press(Qt::Key_5);   // P3 is the only one with another value: it goes to 5 first
        w->edits()->flush();
        const size_t journal_size = w->journal()->size(), steps = w->history().steps();
        const std::string s1 = snap(P1), s2 = snap(P2), s3 = snap(P3);
        press(Qt::Key_5);
        w->edits()->flush();
        note("unchanged", w->status() == meta_status_text(MetaChange{5, std::nullopt, std::nullopt}, false, 0, 3, 0));
        note("no_step", w->history().steps() == steps && w->journal()->size() == journal_size && snap(P1) == s1 &&
                            snap(P2) == s2 && snap(P3) == s3);
        check("same_value", why.empty(), why);
    }

    // paste_keeps: photo 1's settings onto photo 2 leave its rating, flag and label
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        open_at(1);
        press(Qt::Key_P);
        press(Qt::Key_9);   // blue
        const PhotoMeta want = w->history().meta();
        note("p2_marked", want.rating == 5 && want.flag == Flag::Pick && want.label == Label::Blue);
        open_at(0);
        edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        edit("grain_rms_scale", [](RenderSettings& s) { s.grain_rms_scale = 2.0; });
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_C);   // the mask as it is, no window
        click(1);
        loaded();
        press(Qt::CTRL | Qt::Key_V);
        w->edits()->flush();
        note("pasted", w->settings().film == "kodak_portra_400");
        note("meta_kept", w->history().meta() == want && meta_of(P2) == want);
        check("paste_keeps", why.empty(), why);
    }

    // filter
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        // ratings: P1 5, P2 1, P3 5
        open_at(1);
        press(Qt::Key_1);
        open_at(0);
        press(Qt::Key_5);
        note("ratings", rating_of(P1) == 5 && rating_of(P2) == 1 && rating_of(P3) == 5);
        QMenu* fm = menu_titled(*w, qtr(Str::MenuFilter));
        QMenu* rm = menu_titled(*w, qtr(Str::MenuFilterRating));
        QAction* ge = action_texted(rm, qtr(Str::FilterAtLeast));
        QAction* four = action_texted(rm, qtr(Str::ActRating4));
        note("menus", fm && rm && ge && four);
        if (!(fm && rm && ge && four)) {
            check("filter", false, why);
        } else {
            ge->trigger();
            four->trigger();
            const auto filtered = [&](size_t n) {
                return pump_until(
                    [&] { return w->source().photos.size() == n && w->filmstrip()->layout().count == n && w->grid()->layout().count == n; },
                    Clock::now() + std::chrono::seconds(10));
            };
            note("filtered", filtered(2) && w->all_count() == 3 && w->filter().active());
            note("head", w->strip_card()->head().find(L"2 of 3 photos") != std::wstring::npos);
            // the arrows go over the filtered list only
            open_at(0);
            const bool first = w->source().photos[0].path == P1.path;
            send_key(*w, Qt::Key_Right);
            loaded();
            note("arrows", first && w->source().photos[w->current()].path == P3.path);
            send_key(*w, Qt::Key_Left);
            loaded();
            note("arrow_back", w->source().photos[w->current()].path == P1.path);
            // the open photo stops matching: it stays until another is opened
            press(Qt::Key_1);
            settle(500);
            note("sticky", w->source().photos.size() == 2 && w->source().photos[w->current()].path == P1.path && rating_of(P1) == 1);
            click(1);
            loaded();
            const bool gone = pump_until([&] { return w->source().photos.size() == 1; }, Clock::now() + std::chrono::seconds(10));
            note("gone", gone && w->source().photos[0].path == P3.path);
            // Ctrl+L: off and on again, the conditions kept
            const PhotoFilter kept = w->filter();
            send_key(*w, Qt::CTRL | Qt::Key_L);
            const bool off = pump_until([&] { return w->source().photos.size() == 3; }, Clock::now() + std::chrono::seconds(10));
            note("ctrl_l_off", off && !w->filter().enabled && w->filter().rating == 4 && w->filter().any());
            send_key(*w, Qt::CTRL | Qt::Key_L);
            const bool on = pump_until([&] { return w->source().photos.size() < 3; }, Clock::now() + std::chrono::seconds(10));
            note("ctrl_l_on", on && w->filter() == kept);
            // Clear Filter: all back
            QAction* clear = action_texted(fm, qtr(Str::ActFilterClear));
            if (clear) clear->trigger();
            note("clear", clear && pump_until([&] { return w->source().photos.size() == 3 && !w->filter().any(); },
                                              Clock::now() + std::chrono::seconds(10)));
            // a selection of two photos survives a filter rebuild
            open_at(0);
            w->select_all();
            click(2, Qt::ControlModifier);   // P1 and P2 picked (Ctrl+A picked all three; the Ctrl+click took P3 off)
            const std::vector<size_t> picked = strip()->selection().indices();
            PhotoFilter f;
            f.rating = 1;
            f.op = RatingOp::AtLeast;
            f.edited = std::nullopt;
            f.flags = {};
            w->set_filter(f);   // rating >= 1: every photo matches (P1 1, P2 1, P3 5): the list is the same
            settle(300);
            note("selection_same", strip()->selection().indices() == picked && picked.size() == 2);
            PhotoFilter g;
            g.rating = 5;   // only P3 matches (+ the open photo P1 kept): the selection of P1, P2 loses P2
            w->set_filter(g);
            const bool cut = pump_until([&] { return w->source().photos.size() == 2; }, Clock::now() + std::chrono::seconds(10));
            note("selection_kept", cut && strip()->selection().indices().size() == 1 &&
                                       w->source().photos[strip()->selection().indices()[0]].path == P1.path);
            w->set_filter(PhotoFilter{});
            pump_until([&] { return w->source().photos.size() == 3; }, Clock::now() + std::chrono::seconds(10));
            // No photos match, and the Clear button
            PhotoFilter none;
            none.labels = {Label::Yellow};
            w->set_filter(none);
            const bool nothing = pump_until([&] { return w->filter_result().none(); }, Clock::now() + std::chrono::seconds(10));
            note("none", nothing);
            ThumbStrip* s = strip();
            const std::function<void()> orig = s->on_notice;
            int hits = 0;
            s->on_notice = [&] {
                ++hits;
                if (orig) orig();
            };
            for (int y = 4; y < s->height() && hits == 0; y += 6)
                for (int x = 4; x < s->width() && hits == 0; x += 6) {
                    QMouseEvent e(QEvent::MouseButtonPress, QPointF(x, y), s->mapToGlobal(QPointF(x, y)), Qt::LeftButton,
                                  Qt::LeftButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(s, &e);
                }
            s->on_notice = orig;
            const bool cleared = pump_until([&] { return !w->filter().any() && w->source().photos.size() == 3; },
                                            Clock::now() + std::chrono::seconds(10));
            note("clear_button", hits == 1 && cleared);
            check("filter", why.empty(), why);
        }
    }

    // filter_memory: Lock Filter carries the filter to another source; a source's filter is there after a restart
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        PhotoFilter f;
        f.rating = 4;
        w->set_filter(f);   // the catalog's list: rating >= 4
        pump_until([&] { return w->source().photos.size() == 2; }, Clock::now() + std::chrono::seconds(10));
        w->set_filter_lock(true);
        note("locked", w->filter_locked());
        w->open_photo(px);   // another source (one photo, not added to the catalog): the locked filter goes with it
        loaded();
        settle(400);
        note("carried", w->filter().rating == 4 && w->filter().active() && w->all_count() == 1);
        w->set_filter_lock(false);   // this source keeps the filter it shows
        w->show_catalog_photos();    // the catalog's list again: its own remembered filter
        loaded();
        note("own_filter", w->filter().rating == 4);
        w->set_filter(PhotoFilter{});
        pump_until([&] { return w->source().photos.size() == 3; }, Clock::now() + std::chrono::seconds(10));
        PhotoFilter g;
        g.flags = {Flag::Pick};
        w->set_filter(g);   // the list's filter to remember: Picked
        settle(300);
        note("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            print_line(line + " reopen: " + up, o.report);
            tidy();
            return 1;
        }
        dpr = w->devicePixelRatioF();
        if (!strip()->isVisible()) w->set_filmstrip(true);
        loaded();
        note("remembered", w->filter().flags == std::set<Flag>{Flag::Pick} && w->filter().active() &&
                               w->filter().rating == 0 && !w->filter_locked());
        w->set_filter(PhotoFilter{});
        pump_until([&] { return w->source().photos.size() == 3; }, Clock::now() + std::chrono::seconds(10));
        check("filter_memory", why.empty(), why);
    }

    // old_record: a hand-made version 8 record
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const PhotoRef P4 = photo_ref(px);   // the same identity the catalog list will have
        RenderSettings fresh = app_default_settings();
        fresh.grain_seed = grain_seed_of(P4);
        fresh.marks.leak.seed = leak_seed_of(P4);
        PhotoRecord rec{P4, fresh, {}, 1, false, 0};
        HistoryStep step;
        step.control = "film";
        step.settings = fresh;
        step.settings.film = "kodak_portra_400";
        rec.steps.push_back(step);
        Json j = record_json(rec);
        j["version"] = 8;
        j["start"].erase("marks");   // plan 15: a key of format 10, refused in 1..9
        j["start"].erase("geometry");   // plan 15c: a key of format 11, refused in 1..10
        j["start"].erase("scene");   // plan 18: a key of format 13, refused in 1..12
        j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
        j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
        j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
        j["rev"] = 1;
        const std::string old_text = j.dump();
        std::error_code ec;
        fs::create_directories(w->edits()->dir(), ec);
        const fs::path old_file = w->edits()->dir() / (photo_key(P4) + ".json");
        std::ofstream(old_file, std::ios::binary) << old_text;
        note("written", bytes_of(old_file) == old_text);
        w->import_files({px});   // the first imported photo opens: from its record
        const bool opened = loaded() && index_of(px) != size_t(-1) && w->source().photos[w->current()].path == P4.path;
        note("opened", opened);
        note("steps", w->history().steps() == 1);
        note("step_film", w->history().steps() >= 1 && w->history().step(0).control == "film");
        note("settings_film", w->settings().film == "kodak_portra_400");
        note("meta_default", w->history().meta() == PhotoMeta{});
        w->edits()->flush();
        settle(200);
        note("unchanged_open", bytes_of(old_file) == old_text);
        open_at(0);
        w->edits()->flush();
        settle(200);
        note("unchanged_switch", bytes_of(old_file) == old_text);
        open_at(index_of(px));
        press(Qt::Key_3);
        w->edits()->flush();
        settle(200);
        Json r;
        try {
            r = Json::parse(bytes_of(old_file));
        } catch (const std::exception&) {
        }
        note("v9", r.value("version", 0) == kRecordVersion && r.contains("steps") && r["steps"].size() == 2 && r["steps"][1].contains("m") &&
                       r.value("position", size_t(0)) == 2);
        check("old_record", why.empty(), why);
    }
    close();

    // ---- W3: catalog B, 200 photos (the three and 197 with no file)
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        {
            std::unique_ptr<Catalog> c = Catalog::open(b, true);
            std::vector<PhotoRef> list{photo_ref(pa), photo_ref(pb), photo_ref(pc)};
            for (int i = 0; i < 197; ++i) list.push_back(PhotoRef{ghosts / std::format(L"g{:03}.ARW", i), 1000u + uint64_t(i), 1700000000000 + i});
            c->add_photos(list);
        }
        if (const std::string up = start(b, false); !up.empty()) {
            print_line(line + " busy_big: " + up, o.report);
            tidy();
            return 1;
        }
        dpr = w->devicePixelRatioF();
        if (!strip()->isVisible()) w->set_filmstrip(true);
        loaded();
        note("two_hundred", w->source().photos.size() == 200 && w->catalog()->photos().size() == 200);
        const std::vector<PhotoRef> all_refs = w->source().photos;
        w->select_all();
        note("all_picked", strip()->selection().count() == 200);
        const std::vector<PhotoRef> list_before = w->catalog()->photos();
        const std::vector<fs::path> recent_before = w->recent_folders();
        const bool ae_before = w->auto_exposure();
        const size_t journal_before = w->journal()->size();
        // paints of the strip while the op runs
        size_t paints = 0;
        Filter counter;
        counter.f = [&](QEvent* e) {
            if (e->type() == QEvent::Paint) ++paints;
            return false;
        };
        strip()->installEventFilter(&counter);
        const Clock::time_point t0 = Clock::now();
        send_key(*w, Qt::Key_3);   // 200 photos: the worker (nothing pumped: its done has not run)
        const bool busy = w->library_busy();
        note("busy", busy);
        note("bar", w->strip_card()->busy());
        {   // P14b-R16: the bar's text ("Rating 0%") and the head text are there AND drawn (a pen the bar left at NoPen hid both)
            StripCard* sc = w->strip_card();
            note("bar_text", sc->busy_text().find(L'%') != std::wstring::npos && !sc->head().empty());
            const QImage img = sc->grab().toImage();
            const double s = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
            const int W = int(sc->width() * s);
            const QRgb ref = img.pixel(W / 2, int(20 * s));
            const auto ink = [&](int x0, int x1) {   // device px of the info row that differ from the card colour
                size_t n = 0;
                for (int y = int(8 * s); y < int(32 * s); ++y)
                    for (int x = std::max(0, int(x0 * s)); x < std::min(W, int(x1 * s)); ++x)
                        if (img.pixel(x, y) != ref) ++n;
                return n;
            };
            note("head_drawn", ink(12, 250) > 20);
            note("bar_text_drawn", ink(sc->width() - 250, sc->width() - 140) > 20);
        }
        // every refused input, none pumped: the op is still not done
        const auto refused = [&](const char* name, const std::function<void()>& act) {
            w->set_status(L"");
            act();
            const std::wstring s = w->status();
            const bool ok = s.starts_with(L"Busy:") && w->library_busy();
            if (!ok) why += std::string(why.empty() ? "" : ",") + name;
        };
        refused("auto_exposure", [&] {
            w->action(Act::AutoExposure)->setChecked(true);   // as a click on the check box
            w->choose_auto_exposure(true);
            if (w->action(Act::AutoExposure)->isChecked() != w->auto_exposure() || w->auto_exposure()) why += ",ae_check";
        });
        refused("import", [&] { w->import_files({px}); });
        refused("open_folder", [&] { w->open_folder(cc0); });
        refused("drop", [&] {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(QString::fromStdWString(cc0.wstring()))});
            QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w->canvas(), &enter);
            QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w->canvas(), &drop);
        });
        refused("rating_key", [&] { send_key(*w, Qt::Key_5); });
        refused("ctrl_z", [&] { send_key(*w, Qt::CTRL | Qt::Key_Z); });
        note("unchanged_state", w->catalog()->photos() == list_before && w->recent_folders() == recent_before &&
                                    w->auto_exposure() == ae_before && w->source().photos == all_refs);
        const bool ended = pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
        const double op_ms = ms_of(Clock::now() - t0);
        strip()->removeEventFilter(&counter);
        note("op_ended", ended && !w->strip_card()->busy());
        note("repainted", paints > 0 || op_ms < 100);
        w->edits()->flush();
        bool threes = true;
        std::vector<std::string> after(all_refs.size());
        for (size_t i = 0; i < all_refs.size(); ++i) {
            threes = threes && rating_of(all_refs[i]) == 3;
            after[i] = snap(all_refs[i]);
        }
        note("all_three", threes);
        const LibraryGroup* g = w->journal()->to_undo();
        note("one_group", g && g->kind == "meta" && g->count == 200 && w->journal()->size() == journal_before + 1);
        // Ctrl+Z (the grid), Ctrl+Y
        w->set_mode(Mode::Grid);
        send_key(*w, Qt::CTRL | Qt::Key_Z);
        note("undo_busy", w->library_busy() && w->strip_card()->busy());
        pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
        w->edits()->flush();
        bool back = w->status() == text_walked(true, 200, 0);
        for (size_t i = 0; i < all_refs.size() && back; ++i) {
            const std::optional<PhotoRecord> r = record(all_refs[i]);
            back = r && r->position == 0 && rating_of(all_refs[i]) == 0 && snap_text(*r, 1) == after[i];
        }
        note("undo_bytes", back);
        press(Qt::CTRL | Qt::Key_Y);
        pump_until([&] { return !w->library_busy(); }, Clock::now() + std::chrono::seconds(60));
        w->edits()->flush();
        bool again = true;
        for (size_t i = 0; i < all_refs.size() && again; ++i) again = snap(all_refs[i]) == after[i];
        note("redo_bytes", again);
        records += std::format(" busy_op_ms={:.0f} strip_paints={}", op_ms, paints);
        // a close while an op runs waits for it; the records are complete
        w->set_mode(Mode::Develop);
        w->select_all();
        send_key(*w, Qt::Key_4);
        const bool running = w->library_busy();
        const size_t journal_mid = w->journal()->size();
        note("closed_busy", running && close());
        if (const std::string up = start(b, false); !up.empty()) {
            print_line(line + " busy_reopen: " + up, o.report);
            tidy();
            return 1;
        }
        loaded();
        bool fours = true;
        for (const PhotoRef& p : all_refs) fours = fours && rating_of(p) == 4;
        const LibraryGroup* g2 = w->journal()->to_undo();
        note("close_complete", fours && g2 && g2->kind == "meta" && g2->count == 200 && w->journal()->size() == journal_mid + 1);
        close();
        check("busy_big", why.empty(), why);
    }

    // config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same, std::format("user={},cc0={}", user, cc0_same));
    }
    tidy();
    print_line(line + records + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
