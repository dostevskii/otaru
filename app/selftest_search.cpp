#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QToolButton>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/folder_index.hpp"
#include "app/grid_header.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/metadata_panel.hpp"
#include "app/metadata_store.hpp"
#include "app/photo_filter.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/smart_dialog.hpp"
#include "app/strings.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A record as text with its write count left out (every write counts it up)
std::string snap_text(const PhotoRecord& r) {
    nlohmann::json j = record_json(r);
    j.erase("rev");
    return j.dump();
}

// The failed parts of one check, named
struct Why {
    std::string s;
    void operator()(const char* part, bool ok, const std::string& detail = {}) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part + (detail.empty() ? "" : "[" + detail + "]");
    }
};

bool same_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }

// The header reader the window's folder index gets: raw::read_header, after waiting while `hold` is set (at most 20 s)
struct HoldReader {
    std::atomic<bool> hold{false};
    FolderIndex::Reader reader() {
        return [this](const fs::path& p) -> raw::RawHeader {
            const auto t0 = Clock::now();
            while (hold.load() && Clock::now() - t0 < std::chrono::seconds(20)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return raw::read_header(p);
        };
    }
};

// The photo's capture time in ms as the folder index makes it (the file read here, not through the window); -1: none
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

SmartRule rule_of(RuleField f, RuleOp op, int number = 0, std::wstring text = {}) {
    SmartRule r;
    r.field = f;
    r.op = op;
    r.number = number;
    r.text = std::move(text);
    return r;
}

SmartRules rules_of(std::vector<SmartRule> v, bool any = false) {
    SmartRules s;
    s.any = any;
    s.rules = std::move(v);
    return s;
}

}  // namespace

// --selftest-search <CC0 folder> --data-dir <d> (plan 26 task 4): the search box, the keyword filter, Ctrl+F and Ctrl+Backspace on the real window with Qt events.
// <CC0 folder> is read only: three of its photos are copied into a folder of the build tree (<stem>-files); the test catalog <d> lists those, <stem>-app.json is the
// window's scratch app.json. A (Canon) has the keyword Kyoto and the title Gion, B (Nikon) the keyword Osaka, C (Sony) nothing.
// - search: Ctrl+F puts the focus in the box; "kyoto" 300 ms later shows A only; "gion kyoto" A; "gion osaka" none, with the notice and its Clear; the box's clear button: all;
// - typing_keys (Review Focus 1): "P X U 2 7 G E D R N 0 9" and Delete typed into the box change no rating, flag, label, mode or catalog list;
// - ctrl_backspace_in_box (Review Focus 1): with a rejected photo, Ctrl+Backspace in the box erases a word: no box, the catalog list and the journal as they were;
// - esc_ctrlf: Esc: the focus leaves the box, the text stays; Ctrl+F from Loupe and from Develop goes to the Grid and the box;
// - switch_while_typing (Review Focus 2): "osaka" typed in a folder source and All Photos shown before the 300 ms: filters.json holds it for the folder, All Photos keeps its own;
// - per_source_lock: each source has its text; Lock Filter makes the text follow;
// - ctrl_l: Ctrl+L: all of them, the text kept; again: the text filters;
// - keyword_arrow: the Keyword List's arrow: All Photos with the keyword alone (the text gone), the chip, Ctrl+arrow adds to it, the chip's press clears it;
// - live_metadata: with "osaka" typed, a keyword taken off a photo takes it out of the list within a timer, its undo and redo too;
// - remove_rejected (Review Focus 5): Ctrl+Backspace with a filter that hides the rejected photos: the box, Cancel keeps all, OK removes them all, one step, Ctrl+Z; none
//   rejected: the info line; marks not read: refused; Develop: nothing;
// - restart: the texts and the keyword filters come back per source; filters.json is version 2 with them, version 1 without;
// - config: the user's app.json and the CC0 folder untouched.
// Exit 0 when every check passes, else 1.
int selftest_search(const Options& o) {
    const bool design = o.selftest == "search_design";
    if (o.data_dir.empty() || o.photo.empty() || (design && o.pictures.empty())) {
        print_line("selftest-search: usage error: --selftest-search[-design] <CC0 folder> --data-dir <d>" + std::string(design ? " --pictures <dir>" : ""), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), files = normal_path(parent / (stem + L"-files"));
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    const fs::path fa = files / kPhotoA, fb = files / kPhotoB, fc = files / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-search: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-search: data-dir refused: " + why, o.report);
            return 1;
        }
        if (!files.native().starts_with(root.native())) {
            print_line("selftest-search: the photo folder is not under the build tree: " + u8(files), o.report);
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
            print_line("selftest-search: cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(900);
    std::string line = "selftest-search:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") +
                std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-search: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };

    int box_mode = 0;   // 0 Cancel, 1 OK
    std::vector<std::wstring> boxes;   // the text of every box shown
    std::wstring box_title;
    size_t errors = 0;
    // plan 26 task 5: what the window's hooks answer (the rule window, the Rename window, the delete question), the menu popup_menu was given
    HoldReader hold;
    std::optional<SmartAnswer> smart_answer;
    std::vector<std::wstring> smart_titles, smart_names_seen;
    std::vector<SmartRules> smart_rules_seen;
    std::optional<std::wstring> rename_answer;
    bool delete_yes = true;
    size_t delete_asked = 0;
    QMenu* popped = nullptr;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->index_reader = hold.reader();
        n->ask_smart_collection = [&](const std::wstring& title, const std::wstring& name, const SmartRules& rules) -> std::optional<SmartAnswer> {
            smart_titles.push_back(title);
            smart_names_seen.push_back(name);
            smart_rules_seen.push_back(rules);
            return smart_answer;
        };
        n->ask_collection_name = [&](const std::wstring&) { return rename_answer; };
        n->confirm_delete_collection = [&](const std::wstring&) {
            ++delete_asked;
            return delete_yes;
        };
        n->ask_new_collection = [](bool) -> std::optional<MainWindow::NewCollectionAnswer> { return MainWindow::NewCollectionAnswer{L"Plain", false}; };
        n->popup_menu = [&](QMenu& m, QPoint) { popped = &m; };
        n->show_box = [&](QMessageBox& m) {
            boxes.push_back(m.text().toStdWString());
            box_title = m.windowTitle().toStdWString();
            const QString want = qtr(box_mode == 1 ? Str::Ok : Str::Cancel);
            for (QAbstractButton* btn : m.buttons())
                if (btn->text() == want) btn->click();
        };
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (!n->source().photos.empty()) n->show_index(n->current());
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

    PhotoRef PA, PB, PC;
    const auto letter = [&](const PhotoRef& p) { return same_id(p, PA) ? 'A' : same_id(p, PB) ? 'B' : same_id(p, PC) ? 'C' : '?'; };
    const auto letters = [&] {   // the list shown, as its photos' names
        std::string s;
        for (const PhotoRef& p : w->source().photos) s += letter(p);
        return s;
    };
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };
    const auto jsize = [&] { return w->journal()->size(); };
    const auto jpos = [&] { return w->journal()->position(); };
    // everything a stray key could change: the catalog's list size, the journal, the mode, each photo's record
    const auto world = [&] {
        std::string s = std::format("{}|{}|{}|{}|", cat().size(), jsize(), jpos(), int(w->mode()));
        for (const PhotoRef& p : {PA, PB, PC}) s += snap(p) + ";";
        return s;
    };
    const auto journal_op = [&](const LibraryGroup* g) { return g ? copy_group_op(g->extra) : std::string(); };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto clear_focus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    const auto box = [&] { return w->grid_header()->search_box(); };
    // Text as a person types it: each character is a ShortcutOverride, then a key press that carries its text (an action's key when no box takes it)
    const auto type_char = [&](QChar c) {
        const int k = c == u' ' ? int(Qt::Key_Space) : int(c.toUpper().unicode());
        const Qt::KeyboardModifiers m = c.isUpper() ? Qt::ShiftModifier : Qt::NoModifier;
        QWidget* to = w->focusWidget() && w->focusWidget()->isVisible() ? w->focusWidget() : static_cast<QWidget*>(w.get());
        QKeyEvent over(QEvent::ShortcutOverride, k, m, QString(c));
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) {
            QKeyEvent down(QEvent::KeyPress, k, m, QString(c)), up(QEvent::KeyRelease, k, m, QString(c));
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
        } else {
            send_key(*w, QKeyCombination(m, Qt::Key(k)));
        }
    };
    const auto type_text = [&](const QString& t) {
        for (const QChar c : t) type_char(c);
        settle(40);
    };
    // Ctrl+F, the text typed over what was there, then past the 300 ms: committed
    const auto search_for = [&](const QString& t) {
        send_key(*w, Qt::CTRL | Qt::Key_F);
        type_text(t);
        settle(450);
    };
    const auto clear_search = [&] {   // the way a program empties the box: committed after its 300 ms
        clear_focus();
        box()->clear();
        settle(450);
    };
    const auto cell_strip = [&] { return w->mode() == Mode::Grid ? w->grid() : w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(cell_strip(), i, m); };
    const auto pick = [&](const std::vector<size_t>& idx) {
        for (size_t k = 0; k < idx.size(); ++k) click(idx[k], k == 0 ? Qt::NoModifier : Qt::ControlModifier);
        settle(120);
    };
    const auto press_at = [&](QWidget* wd, QPointF p, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QMouseEvent dn(QEvent::MouseButtonPress, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, m);
        QCoreApplication::sendEvent(wd, &dn);
        QMouseEvent up(QEvent::MouseButtonRelease, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, m);
        QCoreApplication::sendEvent(wd, &up);
        settle(60);
    };
    const auto commit_box = [&](QLineEdit* e, const QString& text) {
        e->setFocus(Qt::OtherFocusReason);
        e->setText(text);
        send_key(*w, Qt::Key_Return);
        settle(80);
        clear_focus();
    };
    // the catalog's filters.json as the file says it
    const auto filters_file = [&] { return w->catalog()->library_dir() / L"filters.json"; };
    const auto book_on_disk = [&] {
        FilterBook b;
        FilterBook::parse(bytes_of(filters_file()), b);
        return b;
    };
    const auto text_on_disk = [&](const std::string& key) {
        const FilterBook b = book_on_disk();
        const auto it = b.by_source.find(key);
        return it == b.by_source.end() ? std::wstring(L"<none>") : it->second.text;
    };
    const std::string folder_key = narrow(QString::fromStdWString(files.wstring()).toLower().toStdWString()), all_key = std::string(kCatalogSourceKey);   // the window's filter_source_key
    const auto on_all_photos = [&] { return w->source().name == w->catalog()->name(); };
    MetadataPanel* panel = nullptr;
    const auto keyword_row = [&](const std::wstring& k) -> size_t {
        const std::vector<KeywordRow>& rows = panel->rows();
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].keyword == k) return i;
        return size_t(-1);
    };
    const auto press_arrow = [&](const std::wstring& k, Qt::KeyboardModifiers m) {
        const size_t i = keyword_row(k);
        if (i == size_t(-1)) return false;
        const QRectF r = panel->arrow_rect(i);
        if (r.isEmpty()) return false;
        press_at(panel, r.center(), m);
        settle(450);
        return true;
    };

    // ---- the catalog with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-search: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    panel = w->metadata_panel();
    w->import_files({fa, fb, fc});
    settle(200);
    if (w->source().photos.size() != 3) {
        print_line(line + " no photos: stopped", o.report);
        close();
        tidy();
        return 1;
    }
    PA = w->source().photos[0];
    PB = w->source().photos[1];
    PC = w->source().photos[2];
    const std::vector<PhotoRef> all3 = cat();
    w->set_mode(Mode::Grid);
    pump_until([&] { return !w->library_busy(); }, deadline);
    settle(200);
    // the metadata the rows search by (plan 25's panel, as a person does)
    pick({0});
    commit_box(panel->keyword_edit(), QStringLiteral("Kyoto"));
    commit_box(panel->field_edit(MetaField::Title), QStringLiteral("Gion"));
    pick({1});
    commit_box(panel->keyword_edit(), QStringLiteral("Osaka"));
    pick({0});
    if (w->metadata().get(PA.path).keywords != std::vector<std::wstring>{L"Kyoto"} || w->metadata().get(PB.path).keywords != std::vector<std::wstring>{L"Osaka"}) {
        print_line(line + " metadata not set: stopped", o.report);
        close();
        tidy();
        return 1;
    }

    // "No photos match" is said only once every record is read (else the head says Reading n / N)
    w->edited_marks()->want_all(w->source().photos);
    pump_until([&] { return w->edited_marks()->known() == 3; }, Clock::now() + std::chrono::seconds(30));

    // ---- search
    {
        Why why;
        w->set_mode(Mode::Grid);
        clear_focus();
        send_key(*w, Qt::CTRL | Qt::Key_F);
        settle(60);
        why("focus", w->focusWidget() == box());
        type_text(QStringLiteral("kyoto"));
        why("not_yet", letters() == "ABC");   // 300 ms have not passed
        settle(450);
        why("kyoto", letters() == "A" && w->filter().text == L"kyoto");
        const std::wstring head = w->grid_header()->count();
        why("head", head == grid_count_text(w->source().photos.size(), w->all_count(), w->filmstrip()->selection().count(), w->filter_result(), w->filter()) &&
                        head.find(L"kyoto") != std::wstring::npos);
        search_for(QStringLiteral("gion kyoto"));
        why("and", letters() == "A" && w->filter().text == L"gion kyoto");
        search_for(QStringLiteral("gion osaka"));
        why("none", w->filter_result().none() && letters().find('B') == std::string::npos);   // A is the open photo: it stays in the list
        why("notice", w->grid()->notice() == qtr(Str::NoPhotosMatch) && !w->grid()->notice_button().isEmpty());
        if (w->grid()->on_notice) w->grid()->on_notice();   // Clear
        settle(450);
        why("notice_clear", letters() == "ABC" && !w->filter().any() && box()->text().isEmpty());
        search_for(QStringLiteral("kyoto"));
        why("again", letters() == "A");
        QToolButton* x = box()->findChild<QToolButton*>();
        why("clear_button", x != nullptr);
        if (x) x->click();
        settle(450);
        why("cleared", letters() == "ABC" && !w->filter().any() && box()->text().isEmpty());
        check("search", why.s.empty(), why.s);
    }

    // ---- typing_keys
    {
        Why why;
        clear_focus();
        pick({0});
        const std::string before = world();
        boxes.clear();
        send_key(*w, Qt::CTRL | Qt::Key_F);
        type_text(QStringLiteral("P X U 2 7 G E D R N 0 9"));
        press(Qt::Key_Delete);
        why("text", box()->text() == QStringLiteral("P X U 2 7 G E D R N 0 9"));
        why("same", world() == before && w->mode() == Mode::Grid && cat() == all3 && boxes.empty());
        why("focus", w->focusWidget() == box());
        clear_search();
        check("typing_keys", why.s.empty(), why.s);
    }

    // ---- ctrl_backspace_in_box
    {
        Why why;
        clear_focus();
        pick({0});
        press(Qt::Key_X);   // A is rejected
        const std::string before = world();
        boxes.clear();
        send_key(*w, Qt::CTRL | Qt::Key_F);
        type_text(QStringLiteral("foo bar"));
        press(Qt::CTRL | Qt::Key_Backspace);
        why("word_gone", box()->text() == QStringLiteral("foo "));
        why("same", world() == before && cat() == all3 && boxes.empty());
        clear_search();
        check("ctrl_backspace_in_box", why.s.empty(), why.s);
    }

    // ---- esc_ctrlf
    {
        Why why;
        clear_focus();
        send_key(*w, Qt::CTRL | Qt::Key_F);
        type_text(QStringLiteral("zz"));
        press(Qt::Key_Escape);
        why("esc_leaves", w->focusWidget() != box() && qobject_cast<QLineEdit*>(w->focusWidget()) == nullptr);
        why("text_stays", box()->text() == QStringLiteral("zz") && w->filter().text == L"zz");
        {   // the grid has its keys again (its cells take no focus: the window's own keys): a rating key rates the picked photo, Ctrl+Z is the grid's
            const std::optional<PhotoMeta> m0 = w->edited_marks()->meta(photo_key(PA));
            press(Qt::Key_3);
            const std::optional<PhotoMeta> m1 = w->edited_marks()->meta(photo_key(PA));
            why("grid_keys", m0 && m1 && m0->rating != 3 && m1->rating == 3 && box()->text() == QStringLiteral("zz"));
            press(Qt::CTRL | Qt::Key_Z);
            const std::optional<PhotoMeta> m2 = w->edited_marks()->meta(photo_key(PA));
            why("grid_undo", m2 && m0 && *m2 == *m0);
        }
        clear_search();
        w->set_mode(Mode::Loupe);
        settle(100);
        send_key(*w, Qt::CTRL | Qt::Key_F);
        settle(100);
        why("from_loupe", w->mode() == Mode::Grid && w->focusWidget() == box());
        clear_focus();
        w->set_mode(Mode::Develop);
        settle(100);
        send_key(*w, Qt::CTRL | Qt::Key_F);
        settle(100);
        why("from_develop", w->mode() == Mode::Grid && w->focusWidget() == box());
        clear_focus();
        check("esc_ctrlf", why.s.empty(), why.s);
    }

    // ---- switch_while_typing
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        search_for(QStringLiteral("kyoto"));   // All Photos has its text
        w->open_folder(files);
        settle(200);
        why("folder", !on_all_photos() && !w->filter().any());
        send_key(*w, Qt::CTRL | Qt::Key_F);
        type_text(QStringLiteral("osaka"));
        w->show_catalog_photos();   // before the 300 ms
        settle(450);
        why("on_disk", text_on_disk(folder_key) == L"osaka" && text_on_disk(all_key) == L"kyoto");
        why("all_photos_own", on_all_photos() && w->filter().text == L"kyoto" && box()->text() == QStringLiteral("kyoto") && letters() == "A");
        w->open_folder(files);
        settle(200);
        why("folder_text", w->filter().text == L"osaka" && box()->text() == QStringLiteral("osaka") && letters() == "AB");   // A is the open photo: it stays
        check("switch_while_typing", why.s.empty(), why.s);
    }

    // ---- per_source_lock
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        why("all_text", w->filter().text == L"kyoto" && box()->text() == QStringLiteral("kyoto"));
        w->open_folder(files);
        settle(200);
        why("folder_text", w->filter().text == L"osaka" && box()->text() == QStringLiteral("osaka"));
        w->show_catalog_photos();
        settle(100);
        w->set_filter_lock(true);
        w->open_folder(files);
        settle(200);
        why("lock_follows", w->filter().text == L"kyoto" && box()->text() == QStringLiteral("kyoto") && letters() == "A");
        w->set_filter_lock(false);
        settle(100);
        w->show_catalog_photos();
        settle(100);
        why("all_still", w->filter().text == L"kyoto");
        check("per_source_lock", why.s.empty(), why.s);
    }

    // ---- ctrl_l
    {
        Why why;
        clear_focus();
        w->show_catalog_photos();
        settle(100);
        why("on", letters() == "A" && w->filter().enabled);
        press(Qt::CTRL | Qt::Key_L);
        settle(300);
        why("off", letters() == "ABC" && !w->filter().enabled && w->filter().text == L"kyoto" && box()->text() == QStringLiteral("kyoto"));
        press(Qt::CTRL | Qt::Key_L);
        settle(300);
        why("on_again", letters() == "A" && w->filter().enabled);
        clear_search();
        check("ctrl_l", why.s.empty(), why.s);
    }

    // ---- keyword_arrow
    {
        Why why;
        w->open_folder(files);
        settle(200);
        why("folder_with_text", !on_all_photos() && w->filter().text == L"kyoto");   // per_source_lock's unlock left the folder the text it showed
        const bool kyoto = press_arrow(L"Kyoto", Qt::NoModifier);
        why("arrow_found", kyoto);
        PhotoFilter only_kyoto;
        only_kyoto.keywords = {L"Kyoto"};
        why("goes_to_all_photos", on_all_photos() && w->filter() == only_kyoto && letters() == "A");
        why("chip", !w->grid_header()->parts().keywords.isEmpty() && w->grid_header()->lit().keywords &&
                        w->filter().describe().find(L"Keyword: Kyoto") != std::wstring::npos);
        const bool osaka = press_arrow(L"Osaka", Qt::ControlModifier);
        why("ctrl_arrow_found", osaka);
        why("ctrl_adds", on_all_photos() && w->filter().keywords == std::vector<std::wstring>{L"Kyoto", L"Osaka"} && letters() == "AB");
        const GridHeader::Parts pt = w->grid_header()->parts();
        if (!pt.keywords.isEmpty()) press_at(w->grid_header(), pt.keywords.center());
        settle(450);
        why("chip_clears", !w->filter().any() && letters() == "ABC");
        check("keyword_arrow", why.s.empty(), why.s);
    }

    // ---- live_metadata
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        pick({2});   // C is open and picked
        search_for(QStringLiteral("osaka"));
        why("before", letters() == "BC" && w->filter_result().matched == 1);   // B matches; C is the open photo: it stays, though it is not counted
        const size_t j0 = jpos();   // the position: a step made after undone ones replaces them, the size may stay
        commit_box(panel->keyword_edit(), QStringLiteral("Osaka"));   // Osaka on C: it matches now, within a timer
        settle(500);
        why("added", w->metadata().get(PC.path).keywords == std::vector<std::wstring>{L"Osaka"} && jpos() == j0 + 1,
            std::format("kw={} j={}/{}", w->metadata().get(PC.path).keywords.size(), jpos(), j0));
        why("joins", w->filter_result().matched == 2 && letters() == "BC");
        click(0, Qt::ControlModifier);
        click(1, Qt::ControlModifier);   // B alone is picked, C stays the open photo
        settle(100);
        why("picked_b", w->grid()->selection().count() == 1 && w->grid()->selection().contains(0) && w->current() == 1);
        commit_box(panel->keyword_edit(), QString());   // Osaka off B
        settle(500);
        why("removed", w->metadata().get(PB.path).keywords.empty() && jpos() == j0 + 2,
            std::format("kwB={} j={}/{} letters={}", w->metadata().get(PB.path).keywords.size(), jpos(), j0, letters()));
        why("leaves", letters() == "C" && w->filter_result().matched == 1);
        press(Qt::CTRL | Qt::Key_Z);
        settle(500);
        why("undo_back", w->metadata().get(PB.path).keywords == std::vector<std::wstring>{L"Osaka"} && letters() == "BC" && w->filter_result().matched == 2);
        press(Qt::CTRL | Qt::Key_Y);
        settle(500);
        why("redo_leaves", letters() == "C" && w->filter_result().matched == 1);
        press(Qt::CTRL | Qt::Key_Z);
        settle(500);
        why("back", letters() == "BC");
        press(Qt::CTRL | Qt::Key_Z);   // C's Osaka off again
        settle(500);
        why("c_undone", w->metadata().get(PC.path).keywords.empty() && w->filter_result().matched == 1 && jpos() == j0,
            std::format("kwC={} matched={} j={}/{}", w->metadata().get(PC.path).keywords.size(), w->filter_result().matched, jpos(), j0));
        clear_search();
        check("live_metadata", why.s.empty(), why.s);
    }

    // ---- remove_rejected
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        w->set_filter(PhotoFilter{});
        settle(100);
        clear_focus();
        for (const size_t i : {size_t(0), size_t(2)}) {   // A and C rejected, B picked
            pick({i});
            press(Qt::Key_U);
            press(Qt::Key_X);
        }
        pick({1});
        press(Qt::Key_P);
        PhotoFilter picked;
        picked.flags = {Flag::Pick};
        w->set_filter(picked);   // the filter hides A and C
        settle(300);
        why("picked_only", letters() == "B");
        const size_t j0 = jsize();
        boxes.clear();
        box_mode = 0;
        press(Qt::CTRL | Qt::Key_Backspace);
        why("cancel_box", boxes.size() == 1 && box_title == std::wstring(tr(Str::RemoveCatalogTitle, Lang::En)));
        why("cancel_same", cat() == all3 && jsize() == j0 && letters() == "B");
        boxes.clear();
        box_mode = 1;
        press(Qt::CTRL | Qt::Key_Backspace);
        settle(100);
        w->edits()->flush();
        why("ok_box", boxes.size() == 1);
        why("removed", cat().size() == 1 && same_id(cat()[0], PB) && letters() == "B");
        const LibraryGroup* g = w->journal()->to_undo();
        why("one_step", jsize() == j0 + 1 && g && journal_op(g) == "remove" && g->count == 2);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat() == all3 && letters() == "B");
        // none rejected: the info line
        w->set_filter(PhotoFilter{});
        settle(100);
        for (const size_t i : {size_t(0), size_t(2)}) {
            pick({i});
            press(Qt::Key_U);
        }
        const std::string before = world();
        boxes.clear();
        press(Qt::CTRL | Qt::Key_Backspace);
        why("none_line", w->status() == L"No rejected photos in this source");
        why("none_same", boxes.empty() && world() == before);
        // marks not read: refused, nothing changes
        pick({0});
        press(Qt::Key_X);
        const std::string before2 = world();
        boxes.clear();
        w->edited_marks()->clear();
        press(Qt::CTRL | Qt::Key_Backspace);
        why("reading_line", w->status().find(L"while reading") != std::wstring::npos && w->status().find(L"0 / 3") != std::wstring::npos);
        why("reading_same", boxes.empty() && world() == before2);
        w->edited_marks()->want_all(w->source().photos);
        why("reading_refetched", pump_until([&] { return w->edited_marks()->known() == 3; }, Clock::now() + std::chrono::seconds(30)));
        settle(100);
        // Develop: off
        const size_t j3 = jsize();
        w->set_mode(Mode::Develop);
        settle(100);
        boxes.clear();
        box_mode = 1;
        press(Qt::CTRL | Qt::Key_Backspace);
        why("develop_off", boxes.empty() && cat() == all3 && jsize() == j3);
        w->set_mode(Mode::Grid);
        settle(100);
        pick({0});
        press(Qt::Key_U);
        check("remove_rejected", why.s.empty(), why.s);
    }

    // ---- remove_rejected_copy (plan 26 final review): a rejected master with a picked virtual copy: the box counts both and says the copy goes along
    {
        Why why;
        const auto photos_text = [](size_t n) { return QString::fromStdWString(photos_phrase(n)); };
        w->set_mode(Mode::Grid);
        w->show_catalog_photos();
        settle(100);
        w->set_filter(PhotoFilter{});
        settle(100);
        clear_focus();
        pick({0});
        press(Qt::CTRL | Qt::Key_Apostrophe);   // a virtual copy of A
        why("copy_made", pump_until([&] { return cat().size() == 4; }, Clock::now() + std::chrono::seconds(30)));
        settle(300);
        w->set_mode(Mode::Grid);
        settle(100);
        const auto cell_of = [&](bool copy) {
            for (size_t i = 0; i < w->source().photos.size(); ++i) {
                const PhotoRef& p = w->source().photos[i];
                if (p.path == PA.path && (p.copy != 0) == copy) return i;
            }
            return size_t(-1);
        };
        const size_t mi = cell_of(false), ci = cell_of(true);
        why("cells", mi != size_t(-1) && ci != size_t(-1));
        if (mi != size_t(-1) && ci != size_t(-1)) {
            pick({ci});
            press(Qt::Key_P);
            pick({mi});
            press(Qt::Key_X);
            const size_t j0 = jsize();
            boxes.clear();
            box_mode = 1;
            press(Qt::CTRL | Qt::Key_Backspace);
            settle(100);
            w->edits()->flush();
            why("box_counts_both", boxes.size() == 1 &&
                                       boxes[0] == (qtr(Str::RemoveCatalogQuestion).arg(photos_text(2)) + QLatin1Char(' ') + qtr(Str::RemoveCatalogCopies)).toStdWString());
            why("both_leave", cat().size() == 2 && std::ranges::none_of(cat(), [&](const PhotoRef& p) { return p.path == PA.path; }) && jsize() == j0 + 1);
            why("line_two", w->status().find(photos_text(2).toStdWString()) != std::wstring::npos);
            press(Qt::CTRL | Qt::Key_Z);
            why("undo_both", cat().size() == 4 && std::ranges::any_of(cat(), [&](const PhotoRef& p) { return p.path == PA.path && p.copy != 0; }));
            for (int k = 0; k < 4 && cat() != all3; ++k) {   // the two flag steps, then the copy's creation
                press(Qt::CTRL | Qt::Key_Z);
                settle(150);
            }
            why("copy_undone", pump_until([&] { return cat() == all3; }, Clock::now() + std::chrono::seconds(30)));
            settle(200);
            pick({0});
            press(Qt::Key_U);
        }
        check("remove_rejected_copy", why.s.empty(), why.s);
    }

    // ---- restart
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        PhotoFilter f;
        f.text = L"kyoto";
        f.keywords = {L"Kyoto"};
        w->set_filter(f);
        w->open_folder(files);
        settle(200);
        PhotoFilter g;
        g.text = L"osaka";
        w->set_filter(g);
        settle(100);
        why("v2", bytes_of(filters_file()).find("\"version\":2") != std::string::npos);
        close();
        if (const std::string up = start(a, /*create=*/false); !up.empty()) {
            print_line(line + " restart: " + up, o.report);
            tidy();
            return 1;
        }
        panel = w->metadata_panel();
        settle(300);
        w->show_catalog_photos();
        settle(200);
        why("all_back", w->filter().text == L"kyoto" && w->filter().keywords == std::vector<std::wstring>{L"Kyoto"} && box()->text() == QStringLiteral("kyoto") &&
                            letters() == "A");
        w->open_folder(files);
        settle(200);
        why("folder_back", w->filter().text == L"osaka" && w->filter().keywords.empty() && box()->text() == QStringLiteral("osaka") && letters() == "AB");   // A is the open photo: it stays
        w->set_filter(PhotoFilter{});
        w->show_catalog_photos();
        settle(100);
        w->set_filter(PhotoFilter{});
        settle(200);
        const std::string text = bytes_of(filters_file());
        why("v1", text.find("\"version\":1") != std::string::npos && text.find("\"version\":2") == std::string::npos);
        check("restart", why.s.empty(), why.s);
    }

    // ---- smart collections (plan 26 task 5): the same window, reopened by `restart` above (A is open, none rated, B picked)
    const auto smart_id = [&](const std::wstring& name) -> uint64_t {
        for (const Collection& c : w->collections().list())
            if (c.name == name) return c.id;
        return 0;
    };
    const auto row_name = [](uint64_t id) { return "c:" + std::to_string(id); };
    const auto smart_row = [&](uint64_t id) -> const PresetList::Row* {
        for (size_t i = 0; i < w->collection_list()->rows(); ++i)
            if (w->collection_list()->row_at(i).id == row_name(id)) return &w->collection_list()->row_at(i);
        return nullptr;
    };
    const auto show_smart = [&](uint64_t id) {
        if (w->collection_list()->on_apply) w->collection_list()->on_apply(row_name(id));
        settle(150);
    };
    const auto make_smart = [&](const std::wstring& name, const SmartRules& r) -> uint64_t {
        smart_answer = SmartAnswer{name, r};
        w->new_smart_collection();
        settle(60);
        return smart_id(name);
    };
    const auto members = [&] { return w->filter_result().members; };
    const auto menu_action = [&](Str s) -> QAction* {
        for (QAction* act : w->findChildren<QAction*>())
            if (act->text() == qtr(s)) return act;
        return nullptr;
    };
    const auto last_kind = [&] {
        const LibraryGroup* g = w->journal()->to_undo();
        return g ? g->kind : std::string();
    };
    const auto rating_of = [&](const PhotoRef& p) {
        const std::optional<PhotoMeta> m = w->edited_marks()->meta(photo_key(p));
        return m ? m->rating : -1;
    };
    const fs::path coll_file = [&] { return w->catalog()->collections_file(); }();
    const auto is_smart_id = [&](uint64_t id) { return id != 0 && w->collections().is_smart(id); };
    uint64_t rated = 0;
    w->set_mode(Mode::Grid);
    w->set_filter(PhotoFilter{});
    settle(200);

    if (design) {   // ---- the pictures: no more checks; saved as 5_<name>_<en|ko>_<dark|light>.png
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        bool saved = true;
        const std::vector<FilmName> films{{"kodak_portra_400", L"Kodak Portra 400"}, {"kodak_gold_200", L"Kodak Gold 200"}, {"fuji_pro_400h", L"Fujicolor Pro 400H"}};
        const auto title_of = [](Str s) {
            std::wstring t = qtr(s).toStdWString();   // the language the window has now
            if (t.ends_with(L"\u2026")) t.pop_back();
            return t;
        };
        const auto save = [&](const QPixmap& pix, const std::wstring& name, const std::wstring& tag) {
            saved = pix.save(QString::fromStdWString((o.pictures / (L"5_" + name + L"_" + tag + L".png")).wstring())) && saved;
        };
        w->show_catalog_photos();
        settle(100);
        pick({0});
        commit_box(panel->keyword_edit(), QStringLiteral("Kyoto"));
        smart_answer = SmartAnswer{L"Rated", rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 3)})};
        w->new_smart_collection();
        smart_answer = SmartAnswer{L"Kyoto", rules_of({rule_of(RuleField::Keyword, RuleOp::Is, 0, L"Kyoto")})};
        w->new_smart_collection();
        w->new_collection();   // "Plain"
        settle(100);
        PhotoFilter f;
        f.text = L"kyoto";
        f.keywords = {L"Kyoto"};
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const bool dark : {true, false}) {
                w->set_ui_language(l);
                w->set_theme(dark ? theme::ThemeName::DarkGray : theme::ThemeName::LightGray);
                const std::wstring tag = std::wstring(l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light");
                w->show_catalog_photos();
                w->set_filter(f);
                settle(500);
                save(w->grid_header()->grab(), L"header", tag);
                w->set_filter(PhotoFilter{});
                show_smart(smart_id(L"Kyoto"));
                settle(400);
                {   // the Collections section only (its title, "All Photos", the folder, the rows), cut from the left card
                    const QPixmap full = w->left_panel()->grab();
                    const double dpr = full.devicePixelRatio();
                    const int top = std::max(0, w->collection_list()->mapTo(w->left_panel(), QPoint(0, 0)).y() - 44);
                    save(full.copy(0, int(std::lround(top * dpr)), full.width(), full.height() - int(std::lround(top * dpr))), L"collections", tag);
                }
                SmartCollectionDialog dlg(nullptr, films);
                dlg.set(title_of(Str::SmartNew), L"", SmartRules{});
                dlg.resize(dlg.sizeHint());
                settle(100);
                save(dlg.grab(), L"dialog_new", tag);
                dlg.set(title_of(Str::SmartEdit), L"Looks", rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 3),
                                                                                       rule_of(RuleField::Keyword, RuleOp::Is, 0, L"Kyoto"),
                                                                                       rule_of(RuleField::CaptureDate, RuleOp::InLastDays, 30)}, true));
                dlg.resize(dlg.sizeHint());
                settle(100);
                save(dlg.grab(), L"dialog_edit", tag);
                dlg.set(title_of(Str::SmartEdit), L"Portra", rules_of({rule_of(RuleField::Film, RuleOp::Is, 0, L"kodak_portra_400")}));
                dlg.resize(dlg.sizeHint());
                settle(100);
                save(dlg.grab(), L"dialog_film", tag);
            }
        w->set_ui_language(Lang::En);
        w->set_theme(theme::ThemeName::DarkGray);
        check("pictures", saved);
        close();
        tidy();
        print_line(line + (all ? " PASS" : " FAIL"), o.report);
        return all ? 0 : 1;
    }

    // ---- smart_new: the [+] is a menu; the rule window's answer is a new smart row with a funnel and no number, one journal step
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        clear_focus();
        const size_t j0 = jpos();
        popped = nullptr;
        w->collection_add_button()->click();
        QMenu* plus = popped;
        QAction* make = plus ? action_texted(plus, qtr(Str::SmartNew)) : nullptr;
        why("plus_menu", plus && make && action_texted(plus, qtr(Str::ActNewCollection)));
        const SmartRules want = rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 2)});
        smart_answer = SmartAnswer{L"Rated", want};
        if (make) make->trigger();
        settle(100);
        rated = smart_id(L"Rated");
        why("created", is_smart_id(rated) && w->collections().find(rated)->smart == std::optional<SmartRules>(want) && w->collections().find(rated)->photos.empty());
        why("window", smart_titles.size() == 1 && smart_names_seen.back().empty() && smart_titles.back().find(L"New Smart Collection") == 0 &&
                          smart_titles.back().find(L"\u2026") == std::wstring::npos);
        const PresetList::Row* row = rated ? smart_row(rated) : nullptr;
        why("funnel_row", row && row->smart && row->name == L"Rated");   // the name only: no number
        why("one_step", jpos() == j0 + 1 && last_kind() == "smart_list");
        if (rated) show_smart(rated);
        why("shown", rated && w->source_collection() == rated && w->grid_header()->count().find(L"0 photos") != std::wstring::npos);
        check("smart_new", why.s.empty(), why.s);
    }

    // ---- smart_live (Review Focus 3): the shown smart collection follows a rating, an undo, a keyword within a timer
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        clear_focus();
        pick({0});
        press(Qt::Key_3);   // A 3 stars
        pick({1});
        press(Qt::Key_2);   // B 2 stars
        pick({2});          // C is open
        show_smart(rated);
        why("shown_two", members() == 2 && letters() == "ABC");   // C is the open photo: it stays in the list, uncounted
        press(Qt::Key_3);                                         // C joins within a timer
        settle(450);
        why("c_joins", rating_of(PC) == 3 && members() == 3 && letters() == "ABC");
        click(1);   // B alone is picked and open (the new source had no pick): B stays in the list while it is open, though it leaves the smart collection
        settle(100);
        why("picked_b", w->grid()->selection().count() == 1 && w->grid()->selection().contains(1) && w->current() == 1,
            std::format("sel={} cur={}", w->grid()->selection().count(), w->current()));
        press(Qt::Key_1);                // B leaves within a timer
        settle(450);
        why("b_leaves", rating_of(PB) == 1 && members() == 2 && letters() == "ABC",   // B is not a member now, the open photo is kept
            std::format("ratingB={} members={} letters={}", rating_of(PB), members(), letters()));
        press(Qt::CTRL | Qt::Key_Z);   // the grid's undo of B's star: B is back
        settle(450);
        why("undo_returns", rating_of(PB) == 2 && members() == 3 && letters() == "ABC");
        press(Qt::CTRL | Qt::Key_Y);
        settle(450);
        why("redo_leaves", members() == 2 && letters() == "ABC", std::format("members={} letters={} ratingB={}", members(), letters(), rating_of(PB)));
        press(Qt::CTRL | Qt::Key_Z);
        settle(450);
        why("back_again", members() == 3 && letters() == "ABC");
        // a smart collection by keyword follows a keyword put on a photo
        const uint64_t kyoto = make_smart(L"Kyoto", rules_of({rule_of(RuleField::Keyword, RuleOp::Is, 0, L"Kyoto")}));
        show_smart(kyoto);
        why("kyoto_one", kyoto != 0 && members() == 1 && letters() == "AB",   // A has it; B is the open photo (kept)
            std::format("members={} letters={}", members(), letters()));
        commit_box(panel->keyword_edit(), QStringLiteral("Kyoto"));   // on B, the picked photo
        settle(500);
        why("kyoto_follows", w->metadata().get(PB.path).keywords == std::vector<std::wstring>{L"Kyoto"} && members() == 2,
            std::format("kwB={} members={}", w->metadata().get(PB.path).keywords.size(), members()));
        press(Qt::CTRL | Qt::Key_Z);   // B's keyword off again
        settle(500);
        why("kyoto_undone", w->metadata().get(PB.path).keywords == std::vector<std::wstring>{L"Osaka"} && members() == 1,   // B had Osaka
            std::format("kwB={} members={} letters={} pos={}/{}", w->metadata().get(PB.path).keywords.size(), members(), letters(), jpos(), jsize()));
        check("smart_live", why.s.empty(), why.s);
    }

    // ---- smart_filter: the user's filter sits on top of the smart source and is that source's own
    {
        Why why;
        PhotoFilter picked;
        picked.flags = {Flag::Pick};
        show_smart(rated);   // A 3, B 2 (picked), C 3: all three
        w->set_filter(picked);
        settle(450);
        why("on_top", w->filter() == picked && w->filter_result().matched == 1 && letters().find('B') != std::string::npos && members() == 3);
        w->show_catalog_photos();
        settle(150);
        why("others_clean", !w->filter().any() && letters() == "ABC");
        show_smart(rated);
        why("comes_back", w->filter() == picked && w->filter_result().matched == 1);
        w->set_filter(PhotoFilter{});
        settle(300);
        check("smart_filter", why.s.empty(), why.s);
    }

    // ---- smart_open_photo (review 1, ruling): the open photo stays in a smart list when it is not a member, as in a filtered list (14b R11), until another is opened
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        clear_focus();
        pick({1});   // B (2 stars) is open
        const uint64_t three = make_smart(L"Three", rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 3)}));
        show_smart(three);
        why("b_stays", three != 0 && members() == 2 && letters() == "ABC");
        // the count says the members; the cells hold the kept photo too: the same difference a filtered list has (matched does not count the kept photo)
        why("count_members", w->grid_header()->count().find(L"2 photos") != std::wstring::npos, narrow(w->grid_header()->count()));
        click(0);   // A is opened
        settle(450);
        why("b_leaves", letters() == "AC" && members() == 2 && w->source().photos.size() == 2, letters());
        why("count_matches_cells", w->grid_header()->count().find(L"2 photos") != std::wstring::npos, narrow(w->grid_header()->count()));
        delete_yes = true;
        w->delete_collection(three);   // the later rows count the smart collections
        settle(200);
        w->show_catalog_photos();   // as the next row found it: B open, "Rated" shown
        settle(100);
        pick({1});
        show_smart(rated);
        check("smart_open_photo", why.s.empty(), why.s);
    }

    // ---- smart_edit: Edit... and Rename... are one step each, Ctrl+Z and Ctrl+Y walk the old and new values
    {
        Why why;
        clear_focus();
        const size_t j0 = jpos();
        QMenu* menu = w->collection_menu(rated);
        why("row_menu", menu && action_texted(menu, qtr(Str::SmartEdit)) && action_texted(menu, qtr(Str::PresetRename)) && action_texted(menu, qtr(Str::PresetDelete)));
        const SmartRules ge3 = rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 3)});
        smart_answer = SmartAnswer{L"Rated", ge3};
        if (QAction* edit = menu ? action_texted(menu, qtr(Str::SmartEdit)) : nullptr) edit->trigger();
        settle(450);
        why("window_old", !smart_rules_seen.empty() && smart_rules_seen.back() == rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 2)}) &&
                              smart_names_seen.back() == L"Rated" && smart_titles.back().find(L"Edit Smart Collection") == 0);
        why("edit_list", w->collections().find(rated)->smart == std::optional<SmartRules>(ge3) && members() == 2 && letters() == "ABC" && jpos() == j0 + 1 &&   // B (2 stars) is the open photo: kept, not a member
                             last_kind() == "smart_list",
            std::format("members={} letters={} j={}/{} kind={} shown={}", members(), letters(), jpos(), j0, last_kind(), w->source_collection()));
        rename_answer = L"Four";
        w->rename_collection(rated);
        settle(100);
        why("renamed", w->collections().find(rated)->name == L"Four" && w->source().name == L"Four" && jpos() == j0 + 2 && last_kind() == "smart_list" &&
                           w->collections().find(rated)->smart == std::optional<SmartRules>(ge3),
            std::format("name={} src={} j={}/{} kind={}", narrow(w->collections().find(rated)->name), narrow(w->source().name), jpos(), j0, last_kind()));
        press(Qt::CTRL | Qt::Key_Z);
        settle(450);
        why("undo_name", w->collections().find(rated)->name == L"Rated" && members() == 2);
        press(Qt::CTRL | Qt::Key_Z);
        settle(450);
        why("undo_rules", w->collections().find(rated)->smart != std::optional<SmartRules>(ge3) && members() == 3 && letters() == "ABC");
        press(Qt::CTRL | Qt::Key_Y);
        settle(450);
        why("redo_rules", w->collections().find(rated)->smart == std::optional<SmartRules>(ge3) && members() == 2 && w->collections().find(rated)->name == L"Rated");
        press(Qt::CTRL | Qt::Key_Y);
        settle(450);
        why("redo_name", w->collections().find(rated)->name == L"Four" && w->source().name == L"Four" && jpos() == j0 + 2,
            std::format("name={} src={} j={}/{}", narrow(w->collections().find(rated)->name), narrow(w->source().name), jpos(), j0));
        check("smart_edit", why.s.empty(), why.s);
    }

    // ---- smart_delete: the shown smart collection goes, the source is the folder; Ctrl+Z brings it back at its place with its rules
    {
        Why why;
        clear_focus();
        const size_t index = size_t(std::ranges::find(w->collections().list(), rated, &Collection::id) - w->collections().list().begin());
        const Collection was = *w->collections().find(rated);
        const size_t j0 = jpos();
        delete_asked = 0;
        w->delete_collection(rated);
        settle(300);
        why("asked_gone", delete_asked == 1 && w->collections().find(rated) == nullptr && smart_row(rated) == nullptr && jpos() == j0 + 1 && last_kind() == "smart_list");
        why("to_folder", w->source_collection() == 0 && !on_all_photos());
        press(Qt::CTRL | Qt::Key_Z);
        settle(300);
        const Collection* back = w->collections().find(rated);
        why("restored", back && *back == was && size_t(std::ranges::find(w->collections().list(), rated, &Collection::id) - w->collections().list().begin()) == index);
        why("row_back", smart_row(rated) && smart_row(rated)->smart && w->source_collection() == 0);
        check("smart_delete", why.s.empty(), why.s);
    }

    // ---- smart_refuses: no Add to Collection entry, no drop, no Remove from Collection
    {
        Why why;
        w->new_collection();   // "Plain"
        settle(100);
        const uint64_t plain = smart_id(L"Plain");
        why("plain", plain != 0 && !w->collections().is_smart(plain));
        bool smart_in_menu = false, plain_in_menu = false;
        for (const QAction* act : w->add_to_collection_menu()->actions()) {
            smart_in_menu = smart_in_menu || act->text() == QStringLiteral("Four") || act->text() == QStringLiteral("Kyoto");
            plain_in_menu = plain_in_menu || act->text() == QStringLiteral("Plain");
        }
        why("menu", plain_in_menu && !smart_in_menu);
        if (w->source_collection() != 0 || on_all_photos()) w->open_folder(files);
        settle(200);
        const std::unique_ptr<QMimeData> mime = w->drag_mime(0);
        why("drop", mime && !w->collection_list()->accepts_drop(row_name(rated), mime.get()) && w->collection_list()->accepts_drop(row_name(plain), mime.get()));
        const size_t j0 = jsize();
        QAction* remove = menu_action(Str::ActRemoveFromCollection);
        show_smart(plain);
        const bool plain_on = remove && remove->isEnabled();
        show_smart(rated);
        why("remove_off", remove && plain_on && !remove->isEnabled());
        w->remove_from_collection();
        settle(100);
        why("no_step", jsize() == j0 && w->collections().find(rated)->photos.empty());
        check("smart_refuses", why.s.empty(), why.s);
    }

    // ---- smart_restart: reopened, the smart collections are there with their rules and the file is version 2; none left, version 1
    {
        Why why;
        const SmartRules ge3 = rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 3)});
        const uint64_t kyoto = smart_id(L"Kyoto");
        why("v2", bytes_of(coll_file).find("\"version\":2") != std::string::npos);
        close();
        if (const std::string up = start(a, /*create=*/false); !up.empty()) {
            print_line(line + " smart_restart: " + up, o.report);
            tidy();
            return 1;
        }
        panel = w->metadata_panel();
        settle(300);
        why("back", is_smart_id(rated) && w->collections().find(rated)->smart == std::optional<SmartRules>(ge3) && w->collections().find(rated)->name == L"Four" &&
                        is_smart_id(kyoto) && smart_row(rated) && smart_row(rated)->smart);
        delete_yes = true;
        for (const uint64_t id : {rated, kyoto}) w->delete_collection(id);
        settle(100);
        const std::string text = bytes_of(w->catalog()->collections_file());
        why("v1", text.find("\"version\":1") != std::string::npos && text.find("\"version\":2") == std::string::npos && text.find("smart") == std::string::npos);
        close();
        if (const std::string up = start(a, /*create=*/false); !up.empty()) {
            print_line(line + " smart_restart(2): " + up, o.report);
            tidy();
            return 1;
        }
        panel = w->metadata_panel();
        settle(300);
        why("none", std::ranges::none_of(w->collections().list(), [](const Collection& c) { return c.smart.has_value(); }) && smart_id(L"Plain") != 0);
        check("smart_restart", why.s.empty(), why.s);
    }

    // ---- smart_index: a date rule waits for the folder index (the bar), then holds the photos that have a time
    {
        Why why;
        const fs::path index_dir = w->catalog()->library_dir() / L"index";
        close();
        std::error_code ec;
        why("index_dir_ours", normal_path(index_dir).native().starts_with(a.native()));   // only the scratch catalog's own folder is removed
        if (normal_path(index_dir).native().starts_with(a.native())) fs::remove_all(index_dir, ec);   // its index shard folder
        hold.hold = true;
        if (const std::string up = start(a, /*create=*/false); !up.empty()) {
            hold.hold = false;
            print_line(line + " smart_index: " + up, o.report);
            tidy();
            return 1;
        }
        panel = w->metadata_panel();
        settle(300);
        const uint64_t dated = make_smart(L"Dated", rules_of({rule_of(RuleField::CaptureDate, RuleOp::InLastDays, 36500)}));
        show_smart(dated);
        why("waits", dated != 0 && w->strip_card()->busy() && w->strip_card()->busy_text().find(L'%') != std::wstring::npos && members() == 0);
        hold.hold = false;
        why("done", pump_until([&] { return !w->strip_card()->busy(); }, Clock::now() + std::chrono::seconds(60)));
        settle(450);
        size_t with_time = 0;
        bool all_in = true;
        for (const PhotoRef& p : {PA, PB, PC}) {
            const bool has = taken_of(p) >= 0;
            with_time += has;
            const bool listed = std::ranges::any_of(w->source().photos, [&](const PhotoRef& s) { return same_id(s, p); });
            all_in = all_in && (!has || listed);
        }
        why("content", with_time >= 1 && members() == with_time && all_in);
        w->show_catalog_photos();
        settle(150);
        check("smart_index", why.s.empty(), why.s + std::format(" with_time={}", with_time));
    }

    // ---- smart_film: the film of the photo's current settings is a rule; A's own undo takes it out
    {
        Why why;
        const std::string portra = "kodak_portra_400";
        w->show_catalog_photos();
        settle(100);
        clear_focus();
        pick({0});   // A is open
        w->set_mode(Mode::Develop);
        why("loaded", pump_until([&] { return w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60)));
        settle(300);
        RenderSettings s = w->settings();
        s.film = portra;
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{"film"});
        settle(300);
        why("a_film", w->edited_marks()->film(photo_key(PA)) == std::optional<std::string>(portra) &&
                          w->edited_marks()->film(photo_key(PB)) == std::optional<std::string>(app_default_settings().film));
        w->set_mode(Mode::Grid);
        settle(150);
        pick({2});   // C is open
        const uint64_t id = make_smart(L"Portra", rules_of({rule_of(RuleField::Film, RuleOp::Is, 0, std::wstring(portra.begin(), portra.end()))}));
        show_smart(id);
        why("only_a", id != 0 && members() == 1 && letters() == "AC");   // C is the open photo, not counted
        pick({0});   // A is open
        w->set_mode(Mode::Develop);
        pump_until([&] { return w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
        settle(800);
        press(Qt::CTRL | Qt::Key_Z);   // A's own undo
        settle(450);
        why("undo_leaves", w->edited_marks()->film(photo_key(PA)) == std::optional<std::string>(app_default_settings().film) && members() == 0);
        press(Qt::CTRL | Qt::Key_Y);
        settle(450);
        why("redo_joins", members() == 1);
        press(Qt::CTRL | Qt::Key_Z);
        settle(450);
        w->set_mode(Mode::Grid);
        settle(150);
        check("smart_film", why.s.empty(), why.s);
    }

    // ---- remove_rejected_smart: only the smart source's rejected photos go (B is rejected too, outside it)
    {
        Why why;
        w->show_catalog_photos();
        settle(100);
        clear_focus();
        pick({0});
        press(Qt::Key_X);
        pick({1});
        press(Qt::Key_X);
        const uint64_t kyoto = make_smart(L"Kyoto again", rules_of({rule_of(RuleField::Keyword, RuleOp::Is, 0, L"Kyoto")}));
        show_smart(kyoto);
        why("a_only", kyoto != 0 && members() == 1);
        const size_t j0 = jpos();
        boxes.clear();
        box_mode = 1;
        press(Qt::CTRL | Qt::Key_Backspace);
        settle(100);
        w->edits()->flush();
        why("asks_one", boxes.size() == 1 && boxes.back().find(L"1 photo") != std::wstring::npos && boxes.back().find(L"2 photos") == std::wstring::npos);
        const bool a_gone = std::ranges::none_of(cat(), [&](const PhotoRef& p) { return same_id(p, PA); });
        why("a_removed", cat().size() == 2 && a_gone && std::ranges::any_of(cat(), [&](const PhotoRef& p) { return same_id(p, PB); }) && jpos() == j0 + 1);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", cat() == all3);
        w->show_catalog_photos();
        settle(100);
        pick({0});
        press(Qt::Key_U);
        pick({1});
        press(Qt::Key_P);
        check("remove_rejected_smart", why.s.empty(), why.s);
    }

    // ---- newer_file (Review Focus 4): a collections.json of a newer version shows its rows and refuses New, Edit and Delete; its bytes stay
    {
        Why why;
        const uint64_t id = smart_id(L"Dated");
        close();
        std::string bytes = bytes_of(coll_file);
        const size_t at = bytes.find("\"version\":2");
        why("had_v2", at != std::string::npos);
        if (at != std::string::npos) {
            bytes.replace(at, 11, "\"version\":3");
            std::ofstream out(coll_file, std::ios::binary | std::ios::trunc);
            out << bytes;
        }
        if (const std::string up = start(a, /*create=*/false); !up.empty()) {
            print_line(line + " newer_file: " + up, o.report);
            tidy();
            return 1;
        }
        panel = w->metadata_panel();
        settle(300);
        why("rows", !w->collections().writable() && !w->collections().list().empty() && smart_id(L"Plain") != 0);
        const size_t asked = smart_titles.size(), j0 = jsize();
        smart_answer = SmartAnswer{L"Nope", rules_of({rule_of(RuleField::Rating, RuleOp::AtLeast, 1)})};
        w->new_smart_collection();
        const bool new_said = w->status() == std::wstring(tr(Str::StatusCollectionsNewer));
        w->set_status(L"");
        w->edit_smart_collection(id);
        const bool edit_said = id != 0 && w->status() == std::wstring(tr(Str::StatusCollectionsNewer));
        w->set_status(L"");
        delete_asked = 0;
        w->delete_collection(id);
        const bool delete_said = id != 0 && w->status() == std::wstring(tr(Str::StatusCollectionsNewer));
        why("refused", new_said && edit_said && delete_said && smart_titles.size() == asked && delete_asked == 0 && jsize() == j0);
        why("same_bytes", bytes_of(coll_file) == bytes);
        check("newer_file", why.s.empty(), why.s);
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
