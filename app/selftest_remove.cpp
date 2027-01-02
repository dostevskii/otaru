#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/film_key.hpp"
#include "app/info.hpp"
#include "app/panel.hpp"
#include "app/render_thread.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/thumb_strip.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A record as text with its write count left out (every write counts it up)
std::string snap_text(const PhotoRecord& r) {
    Json j = record_json(r);
    j.erase("rev");
    return j.dump();
}

// The failed parts of one check, named
struct Why {
    std::string s;
    void operator()(const char* part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
};

bool same_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }

}  // namespace

// --selftest-remove <CC0 folder> --data-dir <d> (owner 2026-12-14): Remove from Catalog on the real window with Qt events. <CC0 folder> is read only: three of its
// photos are copied into a folder of the build tree (<stem>-files), the test catalog <d> lists those; <stem>-app.json is the window's scratch app.json.
// - remove_one: Grid, one photo picked, Delete: the box (title, the "Don't show again" checkbox, exactly OK and Cancel, OK the default, Cancel the Esc
//   button); OK: the photo is gone from the catalog's list, library\photos.json, the grid and the filmstrip, one journal group; the three files' size, time
//   and bytes are the same;
// - remove_cancel: Cancel, then Esc: the list, the source, the journal and the files as they were, app.json's bool still true;
// - remove_several: three picked: ONE box, all three gone, ONE group; Ctrl+Z brings all back in the same order, Ctrl+Y removes them again;
// - remove_open_photo: the open photo removed: the next opens; every photo removed: no photo; Ctrl+Z, Ctrl+Z bring them back;
// - remove_menu: the cell menu has Remove from Catalog; a right press on a photo that is not picked picks it; in Develop the Delete key removes nothing
//   (the action is off, it has no key) but the filmstrip's menu removes the open photo; the guide's Delete is not taken;
// - remove_dont_show: ticked + Cancel saves nothing; ticked + OK saves false in app.json and removes; the next Delete removes without a box;
// - remove_collection: a photo of a collection removed: gone from the collection's view, still a member; Ctrl+Z puts it back in the view;
// - remove_master_copies: a master with a virtual copy (each its own settings) removed: both go, their records stay; Ctrl+Z brings both back with their
//   settings, Ctrl+Y removes both, Ctrl+Z again;
// - remove_korean: the box's texts in Korean;
// - config: the user's app.json and the CC0 folder untouched.
// Exit 0 when every check passes, else 1.
int selftest_remove(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-remove: usage error: --selftest-remove <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), files = normal_path(parent / (stem + L"-files"));
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    const fs::path fa = files / kPhotoA, fb = files / kPhotoB, fc = files / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-remove: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-remove: data-dir refused: " + why, o.report);
            return 1;
        }
        if (!wide(files).starts_with(wide(root))) {
            print_line("selftest-remove: the photo folder is not under the build tree: " + u8(files), o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(files, ec);
    };
    tidy();
    {
        std::error_code ec;
        fs::create_directories(files, ec);
        for (const fs::path& f : {pa, pb, pc}) fs::copy_file(f, files / f.filename(), fs::copy_options::overwrite_existing, ec);
        if (ec) {
            print_line("selftest-remove: cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(600);
    std::string line = "selftest-remove:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") +
                std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-remove: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };

    struct BoxSeen {
        std::wstring title, text, check;
        std::vector<std::wstring> buttons;
        std::wstring default_text, escape_text;
    };
    std::vector<BoxSeen> boxes;
    int box_mode = 0;   // 0 Cancel, 1 OK, 2 Esc, 3 tick + OK, 4 tick + Cancel
    std::vector<std::pair<QMenu*, QPoint>> popups;
    std::optional<MainWindow::NewCollectionAnswer> new_answer;
    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->show_copy_dialog = [](CopyDialog&) { return true; };
        n->ask_new_collection = [&](bool) { return new_answer; };
        n->popup_menu = [&](QMenu& m, QPoint g) { popups.emplace_back(&m, g); };
        n->show_box = [&](QMessageBox& m) {
            BoxSeen b;
            b.title = m.windowTitle().toStdWString();
            b.text = m.text().toStdWString();
            if (m.checkBox()) b.check = m.checkBox()->text().toStdWString();
            for (QAbstractButton* btn : m.buttons()) b.buttons.push_back(btn->text().toStdWString());
            if (m.defaultButton()) b.default_text = m.defaultButton()->text().toStdWString();
            if (m.escapeButton()) b.escape_text = m.escapeButton()->text().toStdWString();
            boxes.push_back(b);
            if ((box_mode == 3 || box_mode == 4) && m.checkBox()) m.checkBox()->setChecked(true);
            if (box_mode == 2) {
                if (m.escapeButton()) m.escapeButton()->click();   // what the Esc key does
                return;
            }
            const QString want = qtr(box_mode == 1 || box_mode == 3 ? Str::Ok : Str::Cancel);
            for (QAbstractButton* btn : m.buttons())
                if (btn->text() == want) btn->click();
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        if (!n->source().photos.empty()) n->show_index(n->current());
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        if (!w->filmstrip()->isVisible()) w->set_filmstrip(true);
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
        if (w->mode() == Mode::Grid || w->mode() == Mode::Compare) {   // nothing is presented there: the photo's History is there already
            settle(80);
            return true;
        }
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(40));
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto cell_strip = [&] { return w->mode() == Mode::Grid ? w->grid() : w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(cell_strip(), i, m); };
    const auto open_at = [&](size_t i) {
        click(i);
        return loaded();
    };
    const auto pick = [&](const std::vector<size_t>& idx) {
        for (size_t k = 0; k < idx.size(); ++k) click(idx[k], k == 0 ? Qt::NoModifier : Qt::ControlModifier);
        if (!idx.empty()) loaded();
        settle(60);
    };
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto in_catalog = [&](const PhotoRef& p) {
        return std::any_of(cat().begin(), cat().end(), [&](const PhotoRef& r) { return same_id(r, p); });
    };
    const auto in_source = [&](const PhotoRef& p) {
        return std::any_of(w->source().photos.begin(), w->source().photos.end(), [&](const PhotoRef& r) { return same_id(r, p); });
    };
    const auto in_strips = [&](const PhotoRef& p) { return w->grid()->holds(photo_key(p)) || w->filmstrip()->holds(photo_key(p)); };
    const auto shown = [&] {
        const size_t i = w->current();
        return i < w->source().photos.size() ? w->source().photos[i] : PhotoRef{};
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto exposure_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_settings(*r).exposure_ev : -99.0;
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto photos_json_count = [&]() -> size_t {
        try {
            return Json::parse(bytes_of(w->catalog()->library_dir() / L"photos.json"))["photos"].size();
        } catch (const std::exception&) {
            return size_t(-1);
        }
    };
    const auto file_state = [&] {
        std::error_code ec;
        std::string s;
        for (const fs::path& f : {fa, fb, fc})
            s += std::format("{}:{}:{};", fs::file_size(f, ec), fs::last_write_time(f, ec).time_since_epoch().count(), fnv1a64(bytes_of(f)));
        return s;
    };
    const auto text_walked = [&](bool undo, size_t photos) {
        return qtr(undo ? Str::StatusUndone : Str::StatusRedone)
            .arg(qtr(photos == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(photos)))
            .arg(qulonglong(0))
            .toStdWString();
    };
    const auto photos_text = [&](size_t n) { return qtr(n == 1 ? Str::StripPhoto : Str::StripPhotos).arg(QString::number(n)); };
    const auto confirm_on_disk = [&] { return load_app_config(app_json).confirm_remove_from_catalog; };
    const auto journal_op = [&](const LibraryGroup* g) { return g ? copy_group_op(g->extra) : std::string(); };

    // ---- the catalog with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-remove: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->import_files({fa, fb, fc});
    loaded();
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    const std::vector<PhotoRef> all3 = cat();
    const std::string files0 = file_state();
    w->set_mode(Mode::Grid);

    // ---- remove_one
    {
        Why why;
        pick({1});
        const size_t journal0 = w->journal()->size();
        why("shortcut", w->action(Act::RemoveFromCatalog)->shortcut() == QKeySequence(Qt::Key_Delete) && w->action(Act::RemoveVirtualCopy)->shortcut().isEmpty());
        box_mode = 1;
        boxes.clear();
        press(Qt::Key_Delete);
        w->edits()->flush();
        why("one_box", boxes.size() == 1);
        if (!boxes.empty()) {
            const BoxSeen& b = boxes[0];
            why("title", kMac || b.title == std::wstring(tr(Str::RemoveCatalogTitle, Lang::En)));
            why("text", b.text == qtr(Str::RemoveCatalogQuestion).arg(photos_text(1)).toStdWString() &&
                            b.text.find(L"not deleted") != std::wstring::npos);
            why("checkbox", b.check == L"Don't show again");
            why("two_buttons", b.buttons.size() == 2 && b.buttons[0] == L"OK" && b.buttons[1] == L"Cancel");
            why("default_esc", b.default_text == L"OK" && b.escape_text == L"Cancel");
        }
        why("list", cat().size() == 2 && !in_catalog(P2) && in_catalog(P1) && in_catalog(P3) && photos_json_count() == 2);
        why("source", w->source().photos.size() == 2 && !in_source(P2) && !in_strips(P2) && in_strips(P1) && in_strips(P3));
        const LibraryGroup* g = w->journal()->to_undo();
        why("group", w->journal()->size() == journal0 + 1 && g && g->kind == "virtual_copy" && journal_op(g) == "remove" && g->count == 1);
        why("status", w->status().find(qtr(Str::StatusRemovedFromCatalog).arg(photos_text(1)).toStdWString()) != std::wstring::npos);
        why("files", file_state() == files0);
        why("config_untouched", confirm_on_disk());
        press(Qt::CTRL | Qt::Key_Z);   // back for what follows (remove_several walks it more)
        why("undo", cat() == all3 && w->source().photos == all3 && w->status() == text_walked(true, 1) && photos_json_count() == 3);
        check("remove_one", why.s.empty(), why.s);
    }

    // ---- remove_cancel
    {
        Why why;
        pick({1});
        const size_t journal0 = w->journal()->size();
        const std::string world0 = snap(P1) + snap(P2) + snap(P3);
        for (const int mode : {0, 2}) {   // Cancel, then Esc
            box_mode = mode;
            boxes.clear();
            press(Qt::Key_Delete);
            why(mode == 0 ? "cancel_box" : "esc_box", boxes.size() == 1);
            why(mode == 0 ? "cancel_same" : "esc_same",
                cat() == all3 && w->source().photos == all3 && w->journal()->size() == journal0 && file_state() == files0 && photos_json_count() == 3 &&
                    snap(P1) + snap(P2) + snap(P3) == world0 && confirm_on_disk() && w->confirm_remove());
        }
        check("remove_cancel", why.s.empty(), why.s);
    }

    // ---- remove_several
    {
        Why why;
        pick({0, 1, 2});
        const size_t journal0 = w->journal()->size();
        box_mode = 1;
        boxes.clear();
        press(Qt::Key_Delete);
        w->edits()->flush();
        why("one_box", boxes.size() == 1 && boxes[0].text == qtr(Str::RemoveCatalogQuestion).arg(photos_text(3)).toStdWString());
        why("gone", cat().empty() && w->source().photos.empty() && photos_json_count() == 0 && !in_strips(P1) && !in_strips(P3));
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", w->journal()->size() == journal0 && g && journal_op(g) == "remove" && g->count == 3 && w->journal()->to_redo() == nullptr);   // the undone group of remove_one made way
        why("files", file_state() == files0);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat() == all3 && w->source().photos == all3 && w->status() == text_walked(true, 3));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo", cat().empty() && w->source().photos.empty() && w->status() == text_walked(false, 3));
        press(Qt::CTRL | Qt::Key_Z);
        why("back", cat() == all3 && w->source().photos == all3);
        check("remove_several", why.s.empty(), why.s);
    }

    // ---- remove_open_photo
    {
        Why why;
        pick({0});
        why("open_first", shown().path == P1.path);
        box_mode = 1;
        press(Qt::Key_Delete);
        why("next_src", w->source().photos.size() == 2 && w->current() == 0 && shown().path == P2.path);
        pump_until([&] { return !w->photo().empty(); }, Clock::now() + std::chrono::seconds(20));
        why("next_opens", w->photo() == P2.path);
        w->select_all();
        press(Qt::Key_Delete);
        why("none_left", cat().empty() && w->source().photos.empty() && w->photo().empty());
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_all", cat().size() == 2 && w->source().photos.size() == 2);
        why("reopens", pump_until([&] { return !w->photo().empty(); }, Clock::now() + std::chrono::seconds(20)));   // photos back into a window with none: the first opens
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_first", cat() == all3 && w->source().photos == all3);
        check("remove_open_photo", why.s.empty(), why.s);
    }

    // ---- remove_menu
    {
        Why why;
        pick({0});
        popups.clear();
        w->grid()->on_context(2, QPoint());   // a right press on a photo that is not picked picks it
        why("press_picks", w->grid()->selection().count() == 1 && w->grid()->selection().contains(2) && !popups.empty());
        QAction* in_menu = popups.empty() ? nullptr : action_texted(popups.back().first, qtr(Str::ActRemoveFromCatalog));
        why("menu_entry", in_menu == w->action(Act::RemoveFromCatalog) && in_menu->isEnabled() && in_menu->text() == QString::fromWCharArray(L"Remove from Catalog…"));
        // a right press inside a multi-selection keeps it: the box names all three
        pick({0, 1, 2});
        popups.clear();
        w->grid()->on_context(1, QPoint());
        why("press_keeps", w->grid()->selection().count() == 3 && !popups.empty());
        boxes.clear();
        box_mode = 0;
        if (!popups.empty()) action_texted(popups.back().first, qtr(Str::ActRemoveFromCatalog))->trigger();
        settle(60);
        why("keeps_box", boxes.size() == 1 && boxes[0].text == qtr(Str::RemoveCatalogQuestion).arg(photos_text(3)).toStdWString() && cat() == all3);
        pick({0});
        // Develop: the key does nothing; the filmstrip's menu removes the open photo
        w->set_mode(Mode::Develop);
        open_at(1);
        boxes.clear();
        box_mode = 1;
        why("develop_off", !w->action(Act::RemoveFromCatalog)->isEnabled() && w->action(Act::RemoveFromCatalog)->shortcuts().isEmpty());
        press(Qt::Key_Delete);
        why("key_nothing", boxes.empty() && cat() == all3);
        popups.clear();
        w->filmstrip()->on_context(1, QPoint());
        QAction* strip_entry = popups.empty() ? nullptr : action_texted(popups.back().first, qtr(Str::ActRemoveFromCatalog));
        why("strip_entry", strip_entry && strip_entry->isEnabled());
        if (strip_entry) strip_entry->trigger();
        settle(100);
        w->edits()->flush();
        why("strip_removes", boxes.size() == 1 && cat().size() == 2 && !in_catalog(P2) && !in_source(P2) && w->journal()->to_undo() && journal_op(w->journal()->to_undo()) == "remove" && w->journal()->to_redo() == nullptr);
        why("next_open", w->photo() == P3.path || w->photo() == P1.path);
        loaded();
        w->set_mode(Mode::Grid);
        why("grid_on", w->action(Act::RemoveFromCatalog)->shortcut() == QKeySequence(Qt::Key_Delete));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat() == all3 && w->source().photos == all3);
        // Loupe: Delete works, and the line says where the undo is
        w->set_mode(Mode::Loupe);
        box_mode = 1;
        press(Qt::Key_Delete);
        why("loupe_removes", cat().size() == 2 && w->status().find(qtr(Str::StatusUndoInGrid).toStdWString()) != std::wstring::npos);
        w->set_mode(Mode::Grid);
        press(Qt::CTRL | Qt::Key_Z);
        why("loupe_undo", cat() == all3);
        check("remove_menu", why.s.empty(), why.s);
    }

    // ---- remove_dont_show
    {
        Why why;
        w->set_mode(Mode::Grid);
        pick({1});
        box_mode = 4;   // ticked + Cancel
        boxes.clear();
        press(Qt::Key_Delete);
        why("cancel_saves_nothing", boxes.size() == 1 && cat() == all3 && w->confirm_remove() && confirm_on_disk());
        box_mode = 3;   // ticked + OK
        boxes.clear();
        press(Qt::Key_Delete);
        w->edits()->flush();
        why("ok_removes", boxes.size() == 1 && cat().size() == 2 && !in_catalog(P2));
        why("saved", !w->confirm_remove() && !confirm_on_disk());
        press(Qt::CTRL | Qt::Key_Z);
        why("back", cat() == all3);
        pick({1});
        boxes.clear();
        press(Qt::Key_Delete);
        why("no_box", boxes.empty() && cat().size() == 2 && !in_catalog(P2));
        press(Qt::CTRL | Qt::Key_Z);
        why("back2", cat() == all3);
        QAction* const again = w->action(Act::ConfirmRemove);
        why("unchecked", !again->isChecked());
        again->trigger();   // Settings: the box again, for what follows too
        why("asks_again", again->isChecked() && w->confirm_remove() && confirm_on_disk());
        check("remove_dont_show", why.s.empty(), why.s);
    }

    // ---- remove_collection
    {
        Why why;
        w->set_mode(Mode::Grid);
        new_answer = MainWindow::NewCollectionAnswer{L"Keep", false};
        w->new_collection();
        uint64_t keep = 0;
        for (const Collection& cl : w->collections().list())
            if (cl.name == L"Keep") keep = cl.id;
        pick({1, 2});
        w->add_to_collection(keep);
        w->show_collection(keep);
        loaded();
        why("two_members", keep != 0 && w->source().photos.size() == 2 && w->source_collection() == keep);
        pick({0});   // P2
        box_mode = 1;
        press(Qt::Key_Delete);
        why("gone_from_view", w->source().photos.size() == 1 && !in_source(P2) && in_source(P3) && cat().size() == 2);
        const Collection* c = w->collections().find(keep);
        why("still_member", c && c->photos.size() == 2);
        press(Qt::CTRL | Qt::Key_Z);
        why("back_in_view", w->source().photos.size() == 2 && in_source(P2) && cat() == all3);
        w->show_catalog_photos();
        check("remove_collection", why.s.empty(), why.s);
    }

    // ---- remove_master_copies
    {
        Why why;
        w->set_mode(Mode::Develop);
        open_at(0);
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 1.0; });
        w->edits()->flush();
        press(Qt::CTRL | Qt::Key_Apostrophe);   // the copy opens
        loaded();
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 2.0; });
        w->edits()->flush();
        const PhotoRef C1 = shown();
        w->set_mode(Mode::Grid);
        why("copy_made", C1.copy == 1 && cat().size() == 4 && exposure_of(P1) == 1.0 && exposure_of(C1) == 2.0);
        const std::vector<PhotoRef> list4 = cat();
        const std::string rec_m = snap(P1), rec_c = snap(C1);
        pick({0});   // the master alone
        const size_t journal0 = w->journal()->size();
        box_mode = 1;
        boxes.clear();
        press(Qt::Key_Delete);
        w->edits()->flush();
        why("box_both_photos", boxes.size() == 1 && boxes[0].text == (qtr(Str::RemoveCatalogQuestion).arg(photos_text(2)) + QLatin1Char(' ') + qtr(Str::RemoveCatalogCopies)).toStdWString());
        why("both_gone", cat().size() == 2 && !in_catalog(P1) && !in_catalog(C1) && !in_source(P1) && !in_source(C1) && photos_json_count() == 2);
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_group", w->journal()->size() == journal0 + 1 && g && journal_op(g) == "remove" && g->count == 2);
        why("records_stay", snap(P1) == rec_m && snap(C1) == rec_c);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        why("undo_both", cat() == list4 && w->source().photos == list4 && exposure_of(P1) == 1.0 && exposure_of(C1) == 2.0 && snap(P1) == rec_m &&
                             snap(C1) == rec_c && w->status() == text_walked(true, 2));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo_both", cat().size() == 2 && !in_catalog(P1) && !in_catalog(C1) && w->status() == text_walked(false, 2));
        press(Qt::CTRL | Qt::Key_Z);
        why("back", cat() == list4 && w->source().photos == list4);
        // a copy picked alone goes alone
        pick({1});
        boxes.clear();
        press(Qt::Key_Delete);
        why("copy_alone", cat().size() == 3 && in_catalog(P1) && !in_catalog(C1) && boxes.size() == 1);
        press(Qt::CTRL | Qt::Key_Z);
        why("copy_back", cat() == list4 && exposure_of(C1) == 2.0);
        why("files", file_state() == files0);
        check("remove_master_copies", why.s.empty(), why.s);
    }

    // ---- remove_korean
    {
        Why why;
        w->set_ui_language(Lang::Ko);
        w->set_mode(Mode::Grid);
        pick({2});
        box_mode = 0;
        boxes.clear();
        press(Qt::Key_Delete);
        if (boxes.size() == 1) {
            const BoxSeen& b = boxes[0];
            why("title", kMac || b.title == L"카탈로그에서 제거");
            why("text", b.text == L"사진 1장을 카탈로그에서 제거할까요? 사진 파일은 지워지지 않고 디스크에 그대로 남습니다.");
            why("check", b.check == L"다시 보지 않기");
            why("buttons", b.buttons.size() == 2 && b.buttons[0] == L"확인" && b.buttons[1] == L"취소");
        } else {
            why("one_box", false);
        }
        why("menu_ko", w->action(Act::RemoveFromCatalog)->text() == QString::fromWCharArray(L"카탈로그에서 제거…"));
        why("kept", cat().size() == 4);
        w->set_ui_language(Lang::En);
        why("status_ko", tr(Str::StatusRemovedFromCatalog, Lang::Ko) == L"카탈로그에서 %1 제거함");
        check("remove_korean", why.s.empty(), why.s);
    }
    close();

    // config
    {
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", user && cc0_same && errors == 0, std::format("user={},cc0={},load_errors={}", user, cc0_same, errors));
    }
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
