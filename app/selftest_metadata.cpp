#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/metadata_panel.hpp"
#include "app/metadata_store.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/thumb_strip.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;
using Words = std::vector<std::wstring>;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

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

bool has(const Words& w, const std::wstring& k) { return std::find(w.begin(), w.end(), k) != w.end(); }

}  // namespace

// --selftest-metadata <CC0 folder> --data-dir <d> (plan 25 task 4, P25-R3..R11): the Library right card's Keywords, Keyword List and Metadata sections, Ctrl+K and
// the undo of their steps on the real window with Qt events. <CC0 folder> is read only: three of its photos are copied into a folder of the build tree
// (<stem>-files), the test catalog <d> lists those. Every line is judged by the store's values, the journal's position and the info line.
// - keywords: three picked, Ctrl+K gives the Keyword Tags box the focus, "Kyoto, Japan > Kyoto" + Enter: all three have both, one step, the Keyword List is
//   Japan (a parent: no check), Japan > Kyoto (depth 1, 3, all) and Kyoto (3, all);
// - typing_keys (Review Focus 1): "P X U 2 7 G E" typed in the box changes no rating, flag, label or mode; Esc leaves no step;
// - partial: a keyword on one of two picked photos shows a "*"; deleting a keyword from the text takes it from both;
// - list_click: a Keyword List row (some) puts the keyword on both, again (all) takes it off both, one step each;
// - fields: Title on two photos, then one of them different = Mixed (the hint, an empty box that commits nothing); Copyright;
// - switch_while_typing (Review Focus 2): a Title typed (no Enter) for photo A is written to A when photo B is picked;
// - esc: an edited box and Esc: the shown text again, no step, the box has no focus;
// - undo (Review Focus 3): Grid's Ctrl+Z and Ctrl+Y walk the steps back and forth, the store is each step's value; Ctrl+Z in a box undoes the box's text only;
// - remove_readd: Remove from Catalog lowers the Keyword List's numbers, importing the photo again brings the keywords back;
// - vcopy: a virtual copy shows its master's values, a change on the copy changes the master, copy + master picked is one photo in the step;
// - develop_off: in Develop the key is off and the card is hidden;
// - restart: the window closed and opened again on the same catalog: the same values, the last step undone and done again;
// - tab_keys, mixed_spaces, top_bar_undo, ctrl_k_scroll, close_pending (final review I2, M5, M3, M7, I1): Tab and Shift+Tab move between boxes and keep the panels; a Mixed
//   field committed with spaces commits nothing; the bar's Undo commits a pending text first; Ctrl+K scrolls the box into view; a pending Title is kept when the window closes;
//   unreadable also checks M2 (a refused commit puts the shown text back);
// - undo_skip: a photo changed outside the journal (the store's file, while the window was closed) is skipped by the undo and counted;
// - unreadable (Review Focus 4): a metadata.json that is no JSON: the boxes are read only, Ctrl+K and an edit only tell why, the file's bytes stay.
// --selftest-metadata-design: --pictures <dir>: the right card (Info + the three sections) of one photo and of three, EN and KO, Dark and Light Gray, no checks.
// Exit 0 when every check passes, else 1.
int selftest_metadata(const Options& o) {
    const bool design = o.selftest == "metadata_design";
    const std::string who = design ? "selftest-metadata-design:" : "selftest-metadata:";
    if (o.data_dir.empty() || o.photo.empty() || (design && o.pictures.empty())) {
        print_line(who + " usage error: --selftest-metadata[-design] <CC0 folder> --data-dir <d>" + (design ? " --pictures <dir>" : ""), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), files = normal_path(parent / (stem + L"-files"));
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC;
    const fs::path fa = files / kPhotoA, fb = files / kPhotoB, fc = files / kPhotoC;
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line(who + " not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line(who + " data-dir refused: " + why, o.report);
            return 1;
        }
        if (!files.native().starts_with(root.native())) {
            print_line(who + " the photo folder is not under the build tree: " + u8(files), o.report);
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
            print_line(who + " cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(900);
    std::string line = who;
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") +
                std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(who + " " + name + (ok ? " ok" : " WRONG " + why), o.report);
    };

    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->show_box = [](QMessageBox& m) {   // Remove from Catalog's box: OK
            for (QAbstractButton* btn : m.buttons())
                if (btn->text() == qtr(Str::Ok)) btn->click();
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
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto cell_strip = [&] { return w->mode() == Mode::Grid ? w->grid() : w->filmstrip(); };
    const auto click = [&](size_t i, Qt::KeyboardModifiers m = Qt::NoModifier) { click_cell_of(cell_strip(), i, m); };
    const auto pick = [&](const std::vector<size_t>& idx) {
        for (size_t k = 0; k < idx.size(); ++k) click(idx[k], k == 0 ? Qt::NoModifier : Qt::ControlModifier);
        settle(120);
    };
    const auto pick_p = [&](const std::vector<PhotoRef>& ps) {   // by photo, in the source's order
        std::vector<size_t> idx;
        for (const PhotoRef& p : ps)
            for (size_t i = 0; i < w->source().photos.size(); ++i)
                if (same_id(w->source().photos[i], p)) idx.push_back(i);
        pick(idx);
    };
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto snap = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? snap_text(*r) : std::string("none");
    };

    // ---- the window's own parts
    MetadataPanel* panel = nullptr;
    const auto clear_focus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    const auto focus_on = [&](QLineEdit* e) { return w->focusWidget() == e; };
    const auto kw_edit = [&] { return panel->keyword_edit(); };
    const auto field_edit = [&](MetaField f) { return panel->field_edit(f); };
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
    // The text of a box set, then Enter as the box takes it
    const auto commit_box = [&](QLineEdit* e, const QString& text) {
        e->setFocus(Qt::OtherFocusReason);
        e->setText(text);
        send_key(*w, Qt::Key_Return);
        settle(80);
        clear_focus();
    };
    const auto commit_kw = [&](const QString& text) { commit_box(kw_edit(), text); };
    const auto commit_field = [&](MetaField f, const QString& text) { commit_box(field_edit(f), text); };
    const auto append_kw = [&](const QString& k) { commit_kw(kw_edit()->text().isEmpty() ? k : kw_edit()->text() + QStringLiteral(", ") + k); };
    const auto press_row = [&](size_t i) {
        const QRectF r = panel->row_rect(i);
        QMouseEvent e(QEvent::MouseButtonPress, r.center(), panel->mapToGlobal(r.center()), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(panel, &e);
        settle(80);
    };
    const auto row_index = [&](const std::wstring& keyword) -> size_t {
        const std::vector<KeywordRow>& rows = panel->rows();
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].keyword == keyword) return i;
        return size_t(-1);
    };
    const auto row_of = [&](const std::wstring& keyword) -> const KeywordRow* {
        const size_t i = row_index(keyword);
        return i == size_t(-1) ? nullptr : &panel->rows()[i];
    };
    // the store and the journal
    const auto kws = [&](const PhotoRef& p) { return w->metadata().get(p.path).keywords; };
    const auto fld = [&](const PhotoRef& p, MetaField f) { return w->metadata().get(p.path).fields[size_t(f)]; };
    const auto store_text = [&] {   // every photo's value, one text
        std::string s;
        for (const auto& [path, m] : w->metadata().all()) s += narrow(path) + "=" + metadata_json(m) + ";";
        return s;
    };
    const auto jsize = [&] { return w->journal()->size(); };
    const auto jpos = [&] { return w->journal()->position(); };
    const auto last = [&](const char* what, size_t count) {   // the newest group is a metadata step of this kind with `count` photos and as many data
        const LibraryGroup* g = w->journal()->to_undo();
        if (!g || g->kind != "metadata" || metadata_group_what(g->extra) != what || g->count != count) return false;
        const auto data = w->journal()->data_of(g->id);
        const auto photos = w->journal()->photos_of(g->id);
        return data && photos && data->size() == count && photos->size() == count;
    };
    const auto last_photos = [&]() -> std::vector<PhotoRef> {
        const LibraryGroup* g = w->journal()->to_undo();
        const auto photos = g ? w->journal()->photos_of(g->id) : std::nullopt;
        return photos ? *photos : std::vector<PhotoRef>{};
    };
    const auto photos_text = [&](size_t n) { return QString::fromStdWString(photos_phrase(n)); };
    const auto kw_status = [&](size_t n) { return qtr(Str::StatusKeywordsChanged).arg(photos_text(n)).toStdWString(); };
    const auto field_status = [&](MetaField f, size_t n) { return qtr(Str::StatusMetadataChanged).arg(qtr(Str(int(Str::MetaTitle) + int(f))), photos_text(n)).toStdWString(); };
    const auto walked = [&](bool undo, size_t changed, size_t skipped) {
        return qtr(undo ? Str::StatusUndone : Str::StatusRedone).arg(photos_text(changed)).arg(qulonglong(skipped)).toStdWString();
    };
    const auto shown_text = [&](QLineEdit* e) { return e->text().toStdWString(); };

    // ---- the catalog with the three photos
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line(who + " " + up, o.report);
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
    const PhotoRef P1 = w->source().photos[0], P2 = w->source().photos[1], P3 = w->source().photos[2];
    const fs::path mfile = w->catalog()->metadata_file();
    w->set_mode(Mode::Grid);
    pump_until([&] { return !w->library_busy(); }, deadline);
    settle(200);

    if (design) {
        // ---- the pictures: Info + the sections, one photo and three, each language and theme
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        pick({0});
        commit_kw(QStringLiteral("Kyoto, Japan > Kyoto, Temple, Gion Matsuri"));
        commit_field(MetaField::Title, QStringLiteral("Gion Matsuri, evening"));
        commit_field(MetaField::Caption, QStringLiteral("The procession on Shijo Street"));
        commit_field(MetaField::Creator, QStringLiteral("Test Photographer"));
        commit_field(MetaField::Copyright, QStringLiteral("(c) 2026 Test"));
        commit_field(MetaField::City, QStringLiteral("Kyoto"));
        commit_field(MetaField::Country, QStringLiteral("Japan"));
        pick({1});
        commit_kw(QStringLiteral("Kyoto, Japan > Kyoto, Street"));
        commit_field(MetaField::Title, QStringLiteral("Kamo River"));
        commit_field(MetaField::Country, QStringLiteral("Japan"));
        pick({2});
        commit_kw(QStringLiteral("Japan > Tokyo, Night"));
        commit_field(MetaField::Country, QStringLiteral("Japan"));
        bool saved = true;
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const bool dark : {true, false}) {
                w->set_ui_language(l);
                w->set_theme(dark ? theme::ThemeName::DarkGray : theme::ThemeName::LightGray);
                for (const bool three : {false, true}) {
                    if (three) pick({0, 1, 2});
                    else pick({0});
                    settle(500);
                    const std::wstring tag = std::wstring(three ? L"three" : L"one") + L"_" + (l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light");
                    const QImage info = w->info_panel()->grab().toImage(), meta = w->metadata_card()->grab().toImage();
                    const double dpr = w->devicePixelRatioF();
                    const int gap = int(std::lround(theme::kCardGap * dpr));
                    QImage out(std::max(info.width(), meta.width()), info.height() + gap + meta.height(), QImage::Format_ARGB32_Premultiplied);
                    out.fill(style::colour(style::ui().background));
                    out.setDevicePixelRatio(dpr);
                    {
                        QPainter p(&out);
                        p.drawImage(QPointF(0, 0), info);
                        p.drawImage(QPointF(0, double(info.height() + gap) / dpr), meta);
                    }
                    out.setDevicePixelRatio(1.0);
                    saved = out.save(QString::fromStdWString((o.pictures / (L"task4_card-" + tag + L".png")).wstring())) && saved;
                    saved = panel->grab().save(QString::fromStdWString((o.pictures / (L"task4_panel-full-" + tag + L".png")).wstring())) && saved;
                }
            }
        w->set_ui_language(Lang::En);
        w->set_theme(theme::ThemeName::DarkGray);
        check("pictures", saved);
        close();
        tidy();
        print_line(line + (all ? " PASS" : " FAIL"), o.report);
        return all ? 0 : 1;
    }

    // ---- keywords
    {
        Why why;
        pick({0, 1, 2});
        const size_t size0 = jsize();
        const std::string world0 = snap(P1) + snap(P2) + snap(P3);
        why("card_visible", w->metadata_card()->isVisible() && w->info_panel()->isVisible());
        why("enabled", !kw_edit()->isReadOnly() && !field_edit(MetaField::Title)->isReadOnly());
        press(Qt::CTRL | Qt::Key_K);
        why("focus", focus_on(kw_edit()));
        kw_edit()->setText(QStringLiteral("Kyoto, Japan > Kyoto"));
        press(Qt::Key_Return);
        const Words want{L"Kyoto", L"Japan > Kyoto"};
        why("values", kws(P1) == want && kws(P2) == want && kws(P3) == want);
        why("one_step", jsize() == size0 + 1 && jpos() == jsize() && last("keywords", 3));
        why("status", w->status() == kw_status(3));
        why("on_disk", bytes_of(mfile).find("Japan > Kyoto") != std::string::npos);
        why("records_same", snap(P1) + snap(P2) + snap(P3) == world0);
        const std::vector<KeywordRow>& rows = panel->rows();
        why("list_size", rows.size() == 3);
        if (rows.size() == 3) {
            why("row_japan", rows[0].label == L"Japan" && rows[0].keyword.empty() && rows[0].depth == 0 && rows[0].count == 0);
            why("row_japan_kyoto", rows[1].keyword == L"Japan > Kyoto" && rows[1].label == L"Kyoto" && rows[1].depth == 1 && rows[1].count == 3 &&
                                       rows[1].check == KeywordRow::Check::All);
            why("row_kyoto", rows[2].keyword == L"Kyoto" && rows[2].depth == 0 && rows[2].count == 3 && rows[2].check == KeywordRow::Check::All);
        }
        why("box_text", shown_text(kw_edit()) == L"Kyoto, Japan > Kyoto");
        clear_focus();
        check("keywords", why.s.empty(), why.s);
    }

    // ---- typing_keys (Review Focus 1)
    {
        Why why;
        pick({0});
        const size_t size0 = jsize();
        const size_t pos0 = jpos();
        const std::string world0 = snap(P1) + snap(P2) + snap(P3);
        const Mode mode0 = w->mode();
        press(Qt::CTRL | Qt::Key_K);
        why("focus", focus_on(kw_edit()));
        type_text(QStringLiteral("P X U 2 7 G E"));
        why("typed", kw_edit()->text() == QStringLiteral("P X U 2 7 G E"));
        why("same_photos", snap(P1) + snap(P2) + snap(P3) == world0);
        why("same_mode", w->mode() == mode0);
        why("meta_same", w->info_panel()->meta().rating == 0 && w->info_panel()->meta().flag == Flag::None && w->info_panel()->meta().label == Label::None);
        why("no_step", jsize() == size0 && jpos() == pos0);
        press(Qt::Key_Escape);
        why("esc_text", shown_text(kw_edit()) == L"Kyoto, Japan > Kyoto");
        why("esc_no_step", jsize() == size0 && jpos() == pos0 && kws(P1) == (Words{L"Kyoto", L"Japan > Kyoto"}));
        check("typing_keys", why.s.empty(), why.s);
    }

    // ---- nav_keys (task 4 fix 1): cursor keys in a box stay out of RowUp/RowDown and Prev/Next; Esc after a commit shows the committed text
    {
        Why why;
        pick({1});
        const size_t cur0 = w->current();
        const size_t sel0 = w->grid()->selection().count();
        const size_t size0 = jsize();
        const size_t pos0 = jpos();
        const std::string world0 = store_text();
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        int fired = 0;   // any action the keys trigger (three photos: a row step would not move the selection by itself)
        std::vector<QMetaObject::Connection> links;
        for (QAction* a : w->findChildren<QAction*>()) links.push_back(QObject::connect(a, &QAction::triggered, [&fired] { ++fired; }));
        for (const Qt::Key k : {Qt::Key_Up, Qt::Key_Down, Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Home, Qt::Key_End}) press(k);
        for (const QMetaObject::Connection& c : links) QObject::disconnect(c);
        why("no_action", fired == 0);
        why("current_same", w->current() == cur0);
        why("selection_same", w->grid()->selection().count() == sel0);
        why("journal_same", jsize() == size0 && jpos() == pos0 && store_text() == world0);
        why("focus_kept", focus_on(field_edit(MetaField::Title)));
        // Esc after a commit
        field_edit(MetaField::Title)->setText(QStringLiteral("Fuji"));
        press(Qt::Key_Return);
        why("committed", fld(P2, MetaField::Title) == L"Fuji" && jsize() == size0 + 1);
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        press(Qt::Key_Escape);
        why("esc_shows_committed", field_edit(MetaField::Title)->text() == QStringLiteral("Fuji") && fld(P2, MetaField::Title) == L"Fuji" && jsize() == size0 + 1);
        press(Qt::CTRL | Qt::Key_Z);   // back to no Title for the cases below
        why("undone", fld(P2, MetaField::Title).empty() && jpos() == pos0);
        check("nav_keys", why.s.empty(), why.s);
    }

    // ---- partial
    {
        Why why;
        pick({0, 1, 2});
        commit_kw(QString());   // everything off the three
        why("emptied", kws(P1).empty() && kws(P2).empty() && kws(P3).empty() && last("keywords", 3));
        pick({0});
        commit_kw(QStringLiteral("Japan > Kyoto, Kyoto, Temple"));
        pick({1});
        commit_kw(QStringLiteral("Japan > Kyoto, Kyoto"));
        pick({0, 1});
        why("star_text", shown_text(kw_edit()) == L"Japan > Kyoto, Kyoto, Temple*");
        const size_t size0 = jsize();
        commit_kw(QStringLiteral("Japan > Kyoto, Temple*"));   // "Kyoto, " deleted
        why("kyoto_off_both", kws(P1) == (Words{L"Japan > Kyoto", L"Temple"}) && kws(P2) == (Words{L"Japan > Kyoto"}) && kws(P3).empty());
        why("one_step", jsize() == size0 + 1 && last("keywords", 2));
        why("star_kept", shown_text(kw_edit()) == L"Japan > Kyoto, Temple*");
        check("partial", why.s.empty(), why.s);
    }

    // ---- list_click
    {
        Why why;
        pick({0, 1});
        size_t at = row_index(L"Temple");
        why("temple_some", at != size_t(-1) && panel->rows()[at].check == KeywordRow::Check::Some && panel->rows()[at].count == 1);
        const size_t size0 = jsize();
        if (at != size_t(-1)) press_row(at);
        why("added_to_both", kws(P1) == (Words{L"Japan > Kyoto", L"Temple"}) && kws(P2) == (Words{L"Japan > Kyoto", L"Temple"}));
        why("one_step", jsize() == size0 + 1 && last("keywords", 1) && last_photos() == std::vector<PhotoRef>{P2});   // only B changed
        at = row_index(L"Temple");
        why("temple_all", at != size_t(-1) && panel->rows()[at].check == KeywordRow::Check::All && panel->rows()[at].count == 2);
        if (at != size_t(-1)) press_row(at);
        why("off_both", !has(kws(P1), L"Temple") && !has(kws(P2), L"Temple"));
        why("second_step", jsize() == size0 + 2 && last("keywords", 2));
        why("temple_gone", row_of(L"Temple") == nullptr);
        const size_t gone = jsize();
        press_row(0);   // "Japan": a parent that is no keyword
        why("parent_nothing", jsize() == gone);
        check("list_click", why.s.empty(), why.s);
    }

    // ---- fields
    {
        Why why;
        pick({0, 1});
        const size_t size0 = jsize();
        commit_field(MetaField::Title, QStringLiteral("Gion"));
        why("title_both", fld(P1, MetaField::Title) == L"Gion" && fld(P2, MetaField::Title) == L"Gion" && fld(P3, MetaField::Title).empty());
        why("one_step", jsize() == size0 + 1 && last("title", 2) && w->status() == field_status(MetaField::Title, 2));
        pick({0});
        commit_field(MetaField::Title, QStringLiteral("Kamo"));
        why("one_changed", fld(P1, MetaField::Title) == L"Kamo" && fld(P2, MetaField::Title) == L"Gion" && last("title", 1));
        pick({0, 1});
        why("mixed", field_edit(MetaField::Title)->text().isEmpty() && field_edit(MetaField::Title)->placeholderText() == qtr(Str::MetaMixed));
        const size_t size1 = jsize();
        commit_field(MetaField::Title, QString());   // left empty: nothing
        why("mixed_empty_nothing", jsize() == size1 && fld(P1, MetaField::Title) == L"Kamo" && fld(P2, MetaField::Title) == L"Gion");
        commit_field(MetaField::Copyright, QStringLiteral("(c) 2026 OTARU test"));
        why("copyright_both", fld(P1, MetaField::Copyright) == L"(c) 2026 OTARU test" && fld(P2, MetaField::Copyright) == L"(c) 2026 OTARU test" && last("copyright", 2));
        why("copyright_status", w->status() == field_status(MetaField::Copyright, 2));
        check("fields", why.s.empty(), why.s);
    }

    // ---- switch_while_typing (Review Focus 2)
    {
        Why why;
        pick({0});
        const size_t size0 = jsize();
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        field_edit(MetaField::Title)->selectAll();
        type_text(QStringLiteral("X"));   // no Enter
        why("typed", field_edit(MetaField::Title)->text() == QStringLiteral("X") && jsize() == size0);
        pick({1});   // photo B is picked while the text is pending
        why("a_written", fld(P1, MetaField::Title) == L"X");
        why("b_same", fld(P2, MetaField::Title) == L"Gion");
        why("one_step", jsize() == size0 + 1 && last("title", 1) && last_photos() == std::vector<PhotoRef>{P1});
        why("b_shown", field_edit(MetaField::Title)->text() == QStringLiteral("Gion"));
        clear_focus();
        check("switch_while_typing", why.s.empty(), why.s);
    }

    // ---- esc
    {
        Why why;
        pick({1});
        const size_t size0 = jsize();
        const size_t pos0 = jpos();
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        type_text(QStringLiteral("Q"));
        why("edited", field_edit(MetaField::Title)->text() == QStringLiteral("GionQ"));
        press(Qt::Key_Escape);
        why("text_back", field_edit(MetaField::Title)->text() == QStringLiteral("Gion"));
        why("no_step", jsize() == size0 && jpos() == pos0 && fld(P2, MetaField::Title) == L"Gion");
        why("focus_gone", !focus_on(field_edit(MetaField::Title)) && !focus_on(kw_edit()));
        check("esc", why.s.empty(), why.s);
    }

    // ---- undo (Review Focus 3)
    {
        Why why;
        clear_focus();
        const std::string s0 = store_text();
        pick({0, 1, 2});
        append_kw(QStringLiteral("U1"));
        const std::string s1 = store_text();
        commit_field(MetaField::Title, QStringLiteral("T2"));
        const std::string s2 = store_text();
        pick({0, 1});
        commit_field(MetaField::Caption, QStringLiteral("C3"));
        const std::string s3 = store_text();
        why("states_differ", s0 != s1 && s1 != s2 && s2 != s3);
        const size_t top = jsize();
        why("three_steps", jpos() == top);
        const std::string world0 = snap(P1) + snap(P2) + snap(P3);
        press(Qt::CTRL | Qt::Key_Z);
        why("undo3", store_text() == s2 && jpos() == top - 1 && w->status() == walked(true, 2, 0));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo2", store_text() == s1 && jpos() == top - 2 && w->status() == walked(true, 3, 0));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo1", store_text() == s0 && jpos() == top - 3 && w->status() == walked(true, 3, 0));
        why("panel_follows", fld(P1, MetaField::Title) == L"X" && fld(P2, MetaField::Title) == L"Gion" && field_edit(MetaField::Title)->text().isEmpty() &&
                                 field_edit(MetaField::Title)->placeholderText() == qtr(Str::MetaMixed));   // A and B picked, their titles differ
        press(Qt::CTRL | Qt::Key_Y);
        why("redo1", store_text() == s1 && jpos() == top - 2 && w->status() == walked(false, 3, 0));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo2", store_text() == s2 && jpos() == top - 1);
        press(Qt::CTRL | Qt::Key_Y);
        why("redo3", store_text() == s3 && jpos() == top && w->status() == walked(false, 2, 0));
        why("records_same", snap(P1) + snap(P2) + snap(P3) == world0);
        // Ctrl+Z with the focus in a box: that box's text only
        pick({0});
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        const QString before = field_edit(MetaField::Title)->text();
        type_text(QStringLiteral("A"));
        why("typed", field_edit(MetaField::Title)->text() == before + QStringLiteral("A") || field_edit(MetaField::Title)->text() == QStringLiteral("A"));
        press(Qt::CTRL | Qt::Key_Z);
        why("box_undo", field_edit(MetaField::Title)->text() == before);
        why("journal_same", jpos() == top && jsize() == top && store_text() == s3);
        press(Qt::Key_Escape);
        check("undo", why.s.empty(), why.s);
    }

    // ---- remove_readd
    {
        Why why;
        pick({1});
        const size_t u1 = row_of(L"U1") ? row_of(L"U1")->count : 0;
        why("u1_three", u1 == 3);
        const Words kb = kws(P2);
        press(Qt::Key_Delete);   // Remove from Catalog (the box: OK)
        w->edits()->flush();
        settle(200);
        why("removed", cat().size() == 2 && w->source().photos.size() == 2);
        why("count_down", row_of(L"U1") && row_of(L"U1")->count == 2);
        why("store_kept", kws(P2) == kb);
        w->import_files({fb});
        settle(300);
        why("back_in_list", cat().size() == 3);
        why("count_up", row_of(L"U1") && row_of(L"U1")->count == 3);
        why("keywords_back", kws(P2) == kb);
        pick_p({P2});
        why("shown_back", shown_text(kw_edit()) == [&] {
            std::wstring t;
            for (const std::wstring& k : kb) t += (t.empty() ? L"" : L", ") + k;
            return t;
        }());
        check("remove_readd", why.s.empty(), why.s);
    }

    // ---- vcopy
    {
        Why why;
        pick_p({P1});
        press(Qt::CTRL | Qt::Key_Apostrophe);
        w->edits()->flush();
        settle(300);
        PhotoRef C1;
        for (const PhotoRef& p : cat())
            if (p.copy != 0 && p.path == P1.path) C1 = p;
        why("copy_made", C1.copy != 0);
        pick_p({C1});
        why("same_text", shown_text(kw_edit()) == [&] {
            std::wstring t;
            for (const std::wstring& k : kws(P1)) t += (t.empty() ? L"" : L", ") + k;
            return t;
        }());
        commit_field(MetaField::Title, QStringLiteral("ViaCopy"));
        why("master_changed", fld(P1, MetaField::Title) == L"ViaCopy" && fld(C1, MetaField::Title) == L"ViaCopy");
        why("copy_step", last("title", 1) && last_photos() == std::vector<PhotoRef>{C1});
        pick_p({P1, C1});
        const size_t size0 = jsize();
        commit_field(MetaField::Title, QStringLiteral("Both"));
        why("one_photo", jsize() == size0 + 1 && last("title", 1) && last_photos().size() == 1 && last_photos()[0].path == P1.path);
        why("status_one", w->status() == field_status(MetaField::Title, 1));
        check("vcopy", why.s.empty(), why.s);
    }

    // ---- develop_off
    {
        Why why;
        w->set_mode(Mode::Develop);
        pump_until([&] { return !w->photo().empty(); }, Clock::now() + std::chrono::seconds(30));
        settle(200);
        why("action_off", !w->action(Act::Keywords)->isEnabled());
        why("card_hidden", !w->metadata_card()->isVisible() && !w->info_panel()->isVisible());
        press(Qt::CTRL | Qt::Key_K);
        why("no_focus", !focus_on(kw_edit()));
        w->set_mode(Mode::Grid);
        settle(200);
        why("back_on", w->action(Act::Keywords)->isEnabled() && w->metadata_card()->isVisible());
        check("develop_off", why.s.empty(), why.s);
    }

    // ---- tab_keys (final review I2): Tab goes to the next box, the side panels stay
    {
        Why why;
        pick_p({P1});
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        const bool shown0 = w->metadata_card()->isVisible() && w->info_panel()->isVisible();
        press(Qt::Key_Tab);
        why("panels_stay", shown0 && w->metadata_card()->isVisible() && w->info_panel()->isVisible());
        why("next_box", focus_on(field_edit(MetaField::Caption)));
        press(QKeyCombination(Qt::ShiftModifier, Qt::Key_Backtab));
        why("panels_stay_back", w->metadata_card()->isVisible() && w->info_panel()->isVisible());
        why("previous_box", focus_on(field_edit(MetaField::Title)));
        clear_focus();
        check("tab_keys", why.s.empty(), why.s);
    }

    // ---- mixed_spaces (final review M5): a Mixed field committed with only spaces commits nothing
    {
        Why why;
        pick_p({P1});
        commit_field(MetaField::Title, QStringLiteral("M5a"));
        pick_p({P2});
        commit_field(MetaField::Title, QStringLiteral("M5b"));
        pick_p({P1, P2});
        why("mixed", field_edit(MetaField::Title)->text().isEmpty() && field_edit(MetaField::Title)->placeholderText() == qtr(Str::MetaMixed));
        const size_t size0 = jsize();
        commit_field(MetaField::Title, QStringLiteral("   "));
        why("nothing", jsize() == size0 && fld(P1, MetaField::Title) == L"M5a" && fld(P2, MetaField::Title) == L"M5b");
        why("box_back", field_edit(MetaField::Title)->text().isEmpty());
        check("mixed_spaces", why.s.empty(), why.s);
    }

    // ---- top_bar_undo (final review M3): the bar's Undo with a text pending commits it first (as Develop's box), the undo takes that step back, the redo brings it
    {
        Why why;
        pick_p({P3});
        const std::wstring before = fld(P3, MetaField::Title);
        const size_t size0 = jsize();
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        field_edit(MetaField::Title)->selectAll();
        type_text(QStringLiteral("M3x"));
        why("typed", field_edit(MetaField::Title)->text() == QStringLiteral("M3x") && jsize() == size0);
        w->undo();
        settle(100);
        why("made_and_undone", jsize() == size0 + 1 && jpos() == size0 && fld(P3, MetaField::Title) == before);
        w->redo();
        settle(100);
        why("redone", jpos() == size0 + 1 && fld(P3, MetaField::Title) == L"M3x");
        clear_focus();
        check("top_bar_undo", why.s.empty(), why.s);
    }

    // ---- ctrl_k_scroll (final review M7): Ctrl+K scrolls the Keyword Tags box into the card's view
    {
        Why why;
        pick_p({P1});
        QScrollArea* sa = w->metadata_card()->findChild<QScrollArea*>();
        why("scroll_area", sa != nullptr);
        if (sa) {
            sa->setFixedHeight(90);
            settle(100);
            sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->maximum());
            settle(60);
            why("scrolled_away", sa->verticalScrollBar()->maximum() > 0 && kw_edit()->mapTo(sa->viewport(), QPoint(0, 0)).y() < 0);
            press(Qt::CTRL | Qt::Key_K);
            const QPoint at = kw_edit()->mapTo(sa->viewport(), QPoint(0, 0));
            why("in_view", focus_on(kw_edit()) && at.y() >= 0 && at.y() + kw_edit()->height() <= sa->viewport()->height());
            sa->setMinimumHeight(0);
            sa->setMaximumHeight(QWIDGETSIZE_MAX);
            settle(60);
        }
        press(Qt::Key_Escape);
        clear_focus();
        check("ctrl_k_scroll", why.s.empty(), why.s);
    }

    // ---- close_pending (final review I1): a Title typed and not committed is kept when the window closes (the title-bar X moves no focus)
    {
        Why why;
        pick_p({P3});
        const size_t size0 = jsize();
        field_edit(MetaField::Title)->setFocus(Qt::OtherFocusReason);
        field_edit(MetaField::Title)->selectAll();
        type_text(QStringLiteral("Pend"));
        why("typed", field_edit(MetaField::Title)->text() == QStringLiteral("Pend") && jsize() == size0 && fld(P3, MetaField::Title) != L"Pend");
        why("closed", close());
        why("reopened", start(a, /*create=*/false).empty());
        panel = w->metadata_panel();
        w->set_mode(Mode::Grid);
        settle(300);
        why("kept", fld(P3, MetaField::Title) == L"Pend");
        why("one_step", jsize() == size0 + 1 && last("title", 1) && last_photos() == std::vector<PhotoRef>{P3});
        check("close_pending", why.s.empty(), why.s);
    }

    // ---- restart
    std::string after_x;
    size_t size_x = 0, pos_x = 0;
    {
        Why why;
        pick_p({P1, P2});
        append_kw(QStringLiteral("Skp"));
        const LibraryGroup* g = w->journal()->to_undo();
        why("x_step", g && last("keywords", 2));
        after_x = store_text();
        size_x = jsize();
        pos_x = jpos();
        why("closed", close());
        why("reopened", start(a, /*create=*/false).empty());
        panel = w->metadata_panel();
        w->set_mode(Mode::Grid);
        settle(300);
        why("same_values", store_text() == after_x);
        why("same_journal", jsize() == size_x && jpos() == pos_x && last("keywords", 2));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo_last", jpos() == pos_x - 1 && store_text() != after_x && !has(kws(P1), L"Skp") && w->status() == walked(true, 2, 0));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo_last", jpos() == pos_x && store_text() == after_x && w->status() == walked(false, 2, 0));
        check("restart", why.s.empty(), why.s);
    }

    // ---- undo_skip: A changed outside the journal while the window was closed
    {
        Why why;
        why("closed", close());
        {
            MetadataStore outside(mfile);
            PhotoMetadata v = outside.get(P1.path);
            v.keywords.push_back(L"Tamper");
            outside.set({{P1.path, v}});
        }
        why("reopened", start(a, /*create=*/false).empty());
        panel = w->metadata_panel();
        w->set_mode(Mode::Grid);
        settle(300);
        why("tampered_read", has(kws(P1), L"Tamper"));
        press(Qt::CTRL | Qt::Key_Z);
        why("a_skipped", has(kws(P1), L"Skp") && has(kws(P1), L"Tamper"));
        why("b_undone", !has(kws(P2), L"Skp"));
        why("status_skipped", w->status() == walked(true, 1, 1) && jpos() == pos_x - 1);
        check("undo_skip", why.s.empty(), why.s);
    }

    // ---- unreadable (Review Focus 4)
    {
        Why why;
        why("closed", close());
        const std::string garbage = "{ this is not json, a person wrote it";
        {
            std::ofstream out(mfile, std::ios::binary | std::ios::trunc);
            out << garbage;
        }
        why("reopened", start(a, /*create=*/false).empty());
        panel = w->metadata_panel();
        w->set_mode(Mode::Grid);
        settle(300);
        pick({0});
        const size_t size0 = jsize();
        const size_t pos0 = jpos();
        why("read_error", w->metadata().read_error() && !w->metadata().writable() && w->metadata().all().empty());
        why("boxes_off", kw_edit()->isReadOnly() && field_edit(MetaField::Title)->isReadOnly() && field_edit(MetaField::Country)->isReadOnly());
        w->set_status(std::wstring());
        press(Qt::CTRL | Qt::Key_K);
        why("ctrl_k_says", w->status_is(Str::StatusMetadataUnreadable) && !focus_on(kw_edit()));
        w->set_status(std::wstring());
        panel->on_field(MetaField::Title, L"Overwrite");   // what a box's commit would call
        why("edit_says", w->status_is(Str::StatusMetadataUnreadable));
        w->set_status(std::wstring());
        panel->on_list(L"Anything", true);
        why("press_says", w->status_is(Str::StatusMetadataUnreadable));
        field_edit(MetaField::Title)->setText(QStringLiteral("Typed"));   // final review M2: a refused commit puts the shown text back, the reason stays
        w->set_status(std::wstring());
        panel->on_field(MetaField::Title, L"Typed");
        why("refused_box_back", field_edit(MetaField::Title)->text().isEmpty() && w->status_is(Str::StatusMetadataUnreadable));
        why("bytes_same", bytes_of(mfile) == garbage);
        why("journal_same", jsize() == size0 && jpos() == pos0);
        check("unreadable", why.s.empty(), why.s);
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
