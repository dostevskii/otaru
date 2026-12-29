#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/edits_json.hpp"
#include "app/import_copy.hpp"
#include "app/import_dialog.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/main_window.hpp"
#include "app/photo_filter.hpp"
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
constexpr const char* kPhotoX = "Olympus_E-M1MarkIII_16bit_43.ORF";   // the photo already in the catalog (a smaller one)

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

bool has(const std::wstring& text, const std::wstring& part) { return text.find(part) != std::wstring::npos; }

}  // namespace

// --selftest-import <CC0 folder> --data-dir <d> (plan 27 task 4): File > Import… on the real window with Qt events. <CC0 folder> is read only: three of its
// photos (A, B, C) are copied under <d>\card\DCIM\100TEST (the "card": list_drives gives <d>\card) and a fourth (X) under <d>\xsrc, which the catalog lists
// first. The destinations are <d>\photos, photos2 ... The Explorer pickers are fakes (import_pickers: ask_photos / ask_folder), the OS dialog is never shown;
// the window is driven through show_import. <stem>-app.json is the window's scratch app.json. Every part also checks that the card is byte for byte, time for
// time and name for name what it was (source_untouched).
// - explorer_opens (owner H3 2026-12-20): Ctrl+Shift+I opens the window empty and asks nothing; Choose Photos… and Choose Folder… start
//   in the folder the catalog stands in (owner 2026-12-25), a card in the reader and an earlier import or not; an empty
//   answer leaves "Choose photos or a folder" and Import off; Choose Folder… (fake: the card) makes A, B, C the pick (the other rows press Choose Photos… for
//   their pick);
// - import_copy / ctrl_z_after_import: X removed (a journal step), A, B, C imported by date: the files and the catalog +3, the journal as it was, the source
//   Previous Import "· 3", the info line; then Ctrl+Z brings X back (A, B, C stay), the next Ctrl+Z has nothing to undo;
// - remove_and_reimport: Previous Import, Ctrl+A, Delete: the three leave the list, the files stay, "· 0"; Ctrl+Z "· 3", Ctrl+Y gone;
// - reimport: the same three again: "already in the destination", nothing New, Import copies 0 and writes no -2; once more: all in the catalog, Import off;
// - filter_reset: a Picked filter on Previous Import is emptied by the next import, kept when Lock Filter is on;
// - collision: a different file of A's name in the destination: A-2 beside it, the old bytes kept, the info box says it;
// - stop_message: the second read fails with 1167: the warning box says the source is gone and "Not copied: 2", the first photo is in the catalog, no temp file;
// - cancel: cancel() on the first progress: "Import cancelled", only the finished photo in the catalog;
// - add_mode: Add on the card folder: nothing is copied, the card paths are in the list, app.json "mode":"add";
// - korean: the window's title and the info line in Korean; menu_off: no catalog, no Import; the confirm page's Cancel changes nothing, app.json too;
// - previous_row: another source and back: the last import only; a restart brings the row back; a version-2 file: no row, the bytes stay.
// --selftest-import-design --pictures <dir> makes the design pictures instead of testing (4_<name>_<en|ko>_<dark|light>.png).
// Exit 0 when every check passes, else 1.
int selftest_import(const Options& o) {
    const bool design = o.selftest == "import_design";
    if (o.data_dir.empty() || o.photo.empty() || (design && o.pictures.empty())) {
        print_line("selftest-import: usage error: --selftest-import[-design] <CC0 folder> --data-dir <d>" + std::string(design ? " --pictures <dir>" : ""), o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path card = a / L"card", dcim = card / L"DCIM", card_dir = dcim / L"100TEST", xdir = a / L"xsrc";
    const auto dest_n = [&](int i) { return a / (i == 1 ? std::wstring(L"photos") : L"photos" + std::to_wstring(i)); };
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC, px = cc0 / kPhotoX;
    const fs::path ca = card_dir / kPhotoA, cb = card_dir / kPhotoB, cc = card_dir / kPhotoC, xf = xdir / kPhotoX;
    for (const fs::path& f : {pa, pb, pc, px})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-import: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-import: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {   // exact names only
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(a / L"library" / L"last_import.json", ec);
        fs::remove(app_json, ec);
        fs::remove_all(card, ec);
        fs::remove_all(xdir, ec);
        for (int i = 1; i <= 9; ++i) fs::remove_all(dest_n(i), ec);
    };
    tidy();

    const auto soon = [] { return Clock::now() + std::chrono::seconds(60); };   // I2: every wait has a deadline of its own, so a stall shows its cause within a minute
    std::string line = "selftest-import:";
    bool all = true;
    Clock::time_point last_check = Clock::now();
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")") +
                std::format("[{:.0f}s]", ms_of(Clock::now() - last_check) / 1000.0);
        last_check = Clock::now();
        all = all && ok;
        print_line(std::string("selftest-import: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();

    struct BoxSeen {
        std::wstring title, text;
        QMessageBox::Icon icon = QMessageBox::NoIcon;
        std::vector<std::wstring> buttons;
        QPixmap picture;
    };
    std::vector<BoxSeen> boxes;
    int box_mode = 1;   // the Remove box: 0 Cancel, 1 OK
    std::vector<fs::path> photos_asked, folder_asked;   // the start folder each Explorer fake was given
    std::vector<fs::path> photos_answer;
    std::optional<fs::path> folder_answer;
    std::function<void(ImportDialog&)> script;
    std::function<std::vector<Drive>()> drives_now = [&] { return std::vector<Drive>{Drive{card}}; };
    size_t dialogs = 0, errors = 0;
    size_t opened_asks = 0;   // ask_photos calls the last window got before its script ran
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    std::vector<FrameTimes> seen;

    const auto reading = [&](ImportDialog& d) { pump_until([&] { return !d.busy_reading(); }, soon()); };
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->popup_menu = [](QMenu&, QPoint) {};
        n->show_box = [&](QMessageBox& m) {
            BoxSeen b;
            b.title = m.windowTitle().toStdWString();
            b.text = m.text().toStdWString();
            b.icon = m.icon();
            for (QAbstractButton* btn : m.buttons()) b.buttons.push_back(btn->text().toStdWString());
            if (design) {
                m.adjustSize();
                b.picture = m.grab();
            }
            boxes.push_back(b);
            const QString want = qtr(box_mode == 1 ? Str::Ok : Str::Cancel);
            for (QAbstractButton* btn : m.buttons())
                if (m.checkBox() && btn->text() == want) btn->click();   // the Remove box only: it has the "Don't show again" check box; a notice has one OK
        };
        n->list_drives = [&] { return drives_now(); };
        n->import_pickers = [&](ImportDialog& d) {
            d.ask_photos = [&](const fs::path& at) {
                photos_asked.push_back(at);
                return photos_answer;
            };
            d.ask_folder = [&](const fs::path& at) {
                folder_asked.push_back(at);
                return folder_answer;
            };
        };
        n->show_import = [&](ImportDialog& d) {
            ++dialogs;
            const size_t before = photos_asked.size();
            pump_until([&] { return photos_asked.size() > before; }, Clock::now() + std::chrono::milliseconds(300));   // owner H3: no picker opens by itself
            opened_asks = photos_asked.size() - before;
            if (!photos_answer.empty())   // the user presses Choose Photos… (the fake answers `photos_answer`)
                if (auto* b = d.findChild<QPushButton*>(QStringLiteral("import_choose_photos"))) b->click();
            reading(d);
            if (script) script(d);
            if (!d.result()) {   // a script that did not run the copy: the window must end rejected, or cancelled
                if (d.running()) {
                    d.cancel();
                    pump_until([&] { return d.result().has_value(); }, soon());
                } else {
                    d.reject();
                }
            }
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
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, soon());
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
    const auto cat = [&]() -> const std::vector<PhotoRef>& { return w->catalog()->photos(); };
    const auto in_catalog_named = [&](const char* name) {
        return std::any_of(cat().begin(), cat().end(), [&](const PhotoRef& r) { return r.path.filename() == fs::path(name); });
    };
    const auto count_named = [&](std::initializer_list<const char*> names) {
        size_t n = 0;
        for (const char* name : names) n += in_catalog_named(name);
        return n;
    };
    const auto journal_now = [&] { return std::make_pair(w->journal()->position(), w->journal()->size()); };
    const auto row_text = [&](const std::string& id) -> std::optional<std::wstring> {
        for (size_t i = 0; i < w->collection_list()->rows(); ++i)
            if (w->collection_list()->row_at(i).id == id) return w->collection_list()->row_at(i).name;
        return std::nullopt;
    };
    const auto previous_row = [&](size_t n) { return std::wstring(tr(Str::ImportPrevious, language())) + L" \u00b7 " + std::to_wstring(n); };
    const auto photos_text = [&](size_t n) { return photos_phrase(n); };
    const auto done_text = [&](size_t ready, size_t copied, size_t reused) {
        return qtr(Str::ImportDone).arg(QString::fromStdWString(photos_text(ready)), QString::fromStdWString(photos_text(copied)), QString::number(reused)).toStdWString();
    };
    const auto last_import_file = [&] { return w->catalog()->library_dir() / L"last_import.json"; };
    const auto last_import_count = [&]() -> size_t {
        try {
            return Json::parse(bytes_of(last_import_file()))["photos"].size();
        } catch (const std::exception&) {
            return size_t(-1);
        }
    };

    using Tree = std::map<std::wstring, QByteArray>;
    const auto tree_of = [&](const fs::path& dir) { return file_hashes(dir); };
    const auto names_in = [&](const fs::path& dir) {   // the file names under dir, any depth
        std::set<std::string> names;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) names.insert(u8(it->path().filename()));
        return names;
    };
    const auto temp_files_in = [&](const fs::path& dir) {
        size_t n = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == L".otaru-part") ++n;
        return n;
    };
    const auto card_state = [&] {   // the bytes, the times and the listing of every level of the card
        std::string s;
        for (const auto& [name, hash] : tree_of(card)) s += u8(name) + ":" + hash.toHex().toStdString() + ";";
        std::error_code ec;
        for (const fs::path& f : {ca, cb, cc}) s += std::format("{}:{};", fs::file_size(f, ec), fs::last_write_time(f, ec).time_since_epoch().count());
        for (const fs::path& d : {card, dcim, card_dir})
            for (const auto& [name, size, mtime] : listing(d)) s += std::format("{}|{}|{};", u8(fs::path(name)), size, mtime);
        return s;
    };
    const auto config_text = [&] { return bytes_of(app_json); };

    const auto go = [&](ImportDialog& d, const fs::path& dest, Organize org = Organize::ByDate) {   // the Copy mode's whole run
        d.set_mode(ImportMode::Copy);
        d.set_organize(org);
        d.set_destination(dest);
        reading(d);
        d.start();
        if (d.running()) pump_until([&] { return d.result().has_value(); }, soon());   // a start() that did not start: no wait, the row's checks say what is wrong
    };
    const auto run_import = [&](const std::vector<fs::path>& pick, std::function<void(ImportDialog&)> s) {   // Ctrl+Shift+I with the picker answering `pick`
        photos_answer = pick;
        script = std::move(s);
        press(Qt::CTRL | Qt::SHIFT | Qt::Key_I);
        script = nullptr;
        photos_answer.clear();
    };
    const auto remove_previous = [&](Why& why) {   // Previous Import, Ctrl+A, Delete, OK: the last import's photos leave the catalog's list (their files stay)
        std::set<std::string> members;   // I2: what last_import.json lists is checked afterwards: none of it may be in the catalog's list
        try {
            for (const auto& e : Json::parse(bytes_of(last_import_file()))["photos"]) members.insert(e.get<std::string>());
        } catch (const std::exception&) {   // no file yet: nothing to remove
        }
        w->set_mode(Mode::Grid);
        if (const auto on = w->collection_list()->on_apply) on("import");
        settle(100);
        w->select_all();
        box_mode = 1;
        press(Qt::Key_Delete);
        w->edits()->flush();
        const size_t left = size_t(std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& r) { return members.contains(u8(member_path(r))); }));
        if (left > 0) why(("remove_previous_left_" + std::to_string(left)).c_str(), false);
    };
    const auto first_item_state = [&](ImportDialog& d, ItemState s) {
        return !d.items().empty() && std::all_of(d.items().begin(), d.items().end(), [&](const ImportItem& i) { return i.state == s; });
    };

    // ---- the window, the card, X
    if (const std::string up = start(a, /*create=*/true); !up.empty()) {
        print_line("selftest-import: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    {
        std::error_code ec;
        fs::create_directories(card_dir, ec);
        fs::create_directories(xdir, ec);
        for (const auto& [from, to] : {std::pair{pa, ca}, std::pair{pb, cb}, std::pair{pc, cc}, std::pair{px, xf}})
            fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            print_line("selftest-import: cannot copy the photos: " + ec.message(), o.report);
            close();
            tidy();
            return 1;
        }
    }
    w->import_files({xf});   // the one photo of the catalog before any import
    settle(200);
    w->set_mode(Mode::Grid);
    const std::string card0 = card_state();
    const auto card_same = [&] { return card_state() == card0; };
    const std::set<std::string> abc_names{kPhotoA, kPhotoB, kPhotoC};

    if (design) {   // ---- the pictures: no more checks; saved as 4_<name>_<en|ko>_<dark|light>.png
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        bool saved = true;
        const auto save = [&](const QPixmap& pix, const std::wstring& name, const std::wstring& tag) {
            saved = !pix.isNull() && pix.save(QString::fromStdWString((o.pictures / (L"4_" + name + L"_" + tag + L".png")).wstring())) && saved;
        };
        const auto tag_of = [&](Lang l, bool dark) { return std::wstring(l == Lang::En ? L"en" : L"ko") + L"_" + (dark ? L"dark" : L"light"); };
        const auto look = [&](Lang l, bool dark) {
            w->set_ui_language(l);
            w->set_theme(dark ? theme::ThemeName::DarkGray : theme::ThemeName::LightGray);
            settle(200);
        };
        // the small window over the Library (the card's name and a destination of a person, not of this test)
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const bool dark : {true, false}) {
                look(l, dark);
                run_import({ca, cb, cc}, [&](ImportDialog& d) {
                    d.free_space = [](const fs::path&) { return std::optional<uint64_t>(212ull * 1024 * 1024 * 1024); };
                    d.set_mode(ImportMode::Copy);
                    d.set_organize(Organize::ByDate);
                    d.set_destination(L"C:\\Photos\\Kyoto 2026");
                    reading(d);
                    d.adjustSize();
                    settle(150);
                    if (QLabel* from = d.findChild<QLabel*>(QStringLiteral("import_from")))
                        from->setText(qtr(Str::ImportPhotosFrom).arg(QString::fromStdWString(photos_phrase(3)), QStringLiteral("E:\\DCIM\\100MSDCF")));
                    QPixmap win = w->grab();
                    const QPixmap box = d.grab();
                    {
                        QPainter p(&win);
                        const double dpr = win.devicePixelRatio();
                        p.drawPixmap(QPointF((win.width() - box.width()) / (2 * dpr), (win.height() - box.height()) / (2 * dpr)), box);
                    }
                    save(win, L"confirm", tag_of(l, dark));
                });
            }
        // a real import, so that Previous Import has its photos
        look(Lang::En, true);
        run_import({ca, cb, cc}, [&](ImportDialog& d) { go(d, dest_n(1)); });
        // the end notice of a stop with failures, a new name and a temp file left (made up: the strings only)
        for (const Lang l : {Lang::En, Lang::Ko})
            for (const bool dark : {true, false}) {
                look(l, dark);
                ImportResult fake;   // built here: the failure text is in this language, as the copy would have made it
                fake.stop = ImportStop::SourceGone;
                fake.copied = 41;
                fake.not_done = 57;
                fake.failed.push_back({L"E:\\DCIM\\100MSDCF\\DSC01234.ARW", qtr(Str::ImportReadFailed).arg(QStringLiteral("The device is not ready.")).toStdWString()});
                fake.renamed.emplace_back(L"E:\\DCIM\\100MSDCF\\DSC01201.ARW", L"D:\\Photos\\Kyoto 2026\\2026\\2026-12-20\\DSC01201-2.ARW");
                fake.temp_left.push_back(L"D:\\Photos\\Kyoto 2026\\2026\\2026-12-20\\DSC01235.ARW.otaru-part");
                w->show_previous_import();
                settle(400);
                {   // the Collections section only (its title, "All Photos", the rows), cut from the left card, with Previous Import the chosen row
                    const QPixmap full = w->left_panel()->grab();
                    const double dpr = full.devicePixelRatio();
                    const int top = std::max(0, w->collection_list()->mapTo(w->left_panel(), QPoint(0, 0)).y() - 44);
                    save(full.copy(0, int(std::lround(top * dpr)), full.width(), full.height() - int(std::lround(top * dpr))), L"previous", tag_of(l, dark));
                }
                boxes.clear();
                w->finish_import(fake, w->import_options());
                if (!boxes.empty()) save(boxes.back().picture, L"problem", tag_of(l, dark));
                else saved = false;
            }
        look(Lang::En, true);
        check("pictures", saved);
        close();
        tidy();
        print_line(line + (all ? " PASS" : " FAIL"), o.report);
        return all ? 0 : 1;
    }

    // ---- explorer_opens
    {
        Why why;
        settle(500);   // the window's own delayed app.json save (opening the catalog) must land before the bytes are taken: the 300 ms wait for a picker now lets it fall inside
        const std::string config0 = config_text();
        const auto journal0 = journal_now();
        folder_answer = card;
        std::wstring problem0, problem_after_cancel;
        bool off0 = false, page0 = false, folder_pick = false, sum_ok = false;
        size_t items_after_folder = 0;
        run_import({}, [&](ImportDialog& d) {   // the picker's Cancel: an empty answer
            problem0 = d.problem();
            const auto* start_button = d.findChild<QPushButton*>(QStringLiteral("import_start"));
            const auto* problem_label = d.findChild<QLabel*>(QStringLiteral("import_problem"));
            off0 = start_button && !start_button->isEnabled() && problem_label && problem_label->text().toStdWString() == problem0;
            page0 = d.pages()->currentIndex() == 0;
            if (auto* b = d.findChild<QPushButton*>(QStringLiteral("import_choose_photos"))) b->click();   // Choose Photos…: the picker's Cancel (empty answer), the pick stays empty
            problem_after_cancel = d.problem();
            if (auto* b = d.findChild<QPushButton*>(QStringLiteral("import_choose_folder"))) b->click();   // Choose Folder…: the fake gives the card
            reading(d);
            items_after_folder = d.items().size();
            folder_pick = d.skipped_files() == 0 && first_item_state(d, ItemState::New);
            sum_ok = has(d.summary(), L"3");
        });
        why("one_window", dialogs == 1);
        why("no_picker_at_open", opened_asks == 0 && photos_asked.size() == 1);   // the only ask is the one Choose Photos… click below
        why("start_folder", !photos_asked.empty() && photos_asked.back() == parent);
        why("reason", problem0 == std::wstring(tr(Str::ImportNeedPick, language())) && problem_after_cancel == problem0 && off0 && page0);
        why("folder_asked", folder_asked.size() == 1 && !folder_asked.empty() && folder_asked.back() == parent);
        why("folder_pick", items_after_folder == 3 && folder_pick && sum_ok);
        why("cancel_config", config_text() == config0);
        why("cancel_journal", journal_now() == journal0);
        why("cancel_catalog", cat().size() == 1);
        why("cancel_card", card_same());
        folder_answer.reset();
        check("explorer_opens", why.s.empty(), why.s);
    }

    // ---- import_copy and ctrl_z_after_import
    {
        Why why, wz, ws;   // the copy, the Ctrl+Z after it, the card
        const std::string config0 = config_text();
        w->show_catalog_photos();
        settle(100);
        click_cell_of(w->grid(), 0);
        settle(60);
        box_mode = 1;
        press(Qt::Key_Delete);   // X leaves the catalog: one journal step before the import
        w->edits()->flush();
        why("x_gone", cat().empty());
        const auto journal0 = journal_now();
        why("x_step", journal0.second == 1 && journal0.first == 1);
        const size_t boxes0 = boxes.size();
        std::optional<ImportResult> r;
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            go(d, dest_n(1));
            r = d.result();
        });
        why("ran", r && r->stop == ImportStop::Finished && r->copied == 3 && r->reused == 0 && r->ready.size() == 3);
        why("dest_names", names_in(dest_n(1)) == abc_names);
        {   // YYYY\YYYY-MM-DD\name
            bool dated = true;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(dest_n(1), ec), end; !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec)) {
                    const fs::path rel = fs::relative(it->path(), dest_n(1), ec);
                    const fs::path day = rel.parent_path().filename(), year = rel.parent_path().parent_path().filename();
                    dated = dated && year.wstring().size() == 4 && day.wstring().size() == 10 && day.wstring().starts_with(year.wstring());
                }
            why("dated", dated);
        }
        {   // the copies are the card's bytes
            const Tree dt = tree_of(dest_n(1)), ct = tree_of(card_dir);
            bool same = dt.size() == 3 && ct.size() == 3;
            for (const auto& [name, hash] : ct)
                same = same && std::any_of(dt.begin(), dt.end(), [&](const auto& e) { return fs::path(e.first).filename() == fs::path(name).filename() && e.second == hash; });
            why("bytes", same);
        }
        why("catalog", cat().size() == 3 && count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && !in_catalog_named(kPhotoX));
        why("journal_same", journal_now() == journal0);
        why("source", w->source_key() == kImportSourceKey && w->source().photos.size() == 3 && w->source().name == std::wstring(tr(Str::ImportPrevious, language())));
        why("row", row_text("import") == previous_row(3));
        why("line", w->status() == done_text(3, 3, 0) && done_text(3, 3, 0) == L"Imported 3 photos (3 photos copied, 0 already in the destination)");
        why("no_box", boxes.size() == boxes0);
        why("last_import", last_import_count() == 3);
        {
            const AppConfig c = load_app_config(app_json);
            why("app_json", c.import.mode == ImportMode::Copy && c.import.dest == dest_n(1) && c.import.organize == Organize::ByDate && config_text() != config0);
        }
        ws("card", card_same());
        // ctrl_z_after_import: Ctrl+Z walks the step before the import
        const Tree dest_before = tree_of(dest_n(1));
        press(Qt::CTRL | Qt::Key_Z);
        wz("x_back", in_catalog_named(kPhotoX) && count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && cat().size() == 4);
        wz("source", w->source().photos.size() == 3 && w->source_key() == kImportSourceKey);   // X is not part of the import
        wz("journal", w->journal()->position() == 0 && w->journal()->size() == 1);
        press(Qt::CTRL | Qt::Key_Z);
        wz("second_nothing", cat().size() == 4 && count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && journal_now() == std::make_pair(size_t(0), size_t(1)));
        wz("files", tree_of(dest_n(1)) == dest_before);
        ws("card_after", card_same());
        check("import_copy", why.s.empty(), why.s);
        check("ctrl_z_after_import", wz.s.empty(), wz.s);
        check("source_untouched", ws.s.empty(), ws.s);
    }

    // ---- remove_and_reimport
    {
        Why why;
        const Tree dest_before = tree_of(dest_n(1));
        w->set_mode(Mode::Grid);
        w->collection_list()->on_apply("import");
        settle(100);
        why("row_source", w->source_key() == kImportSourceKey && w->source().photos.size() == 3);
        w->select_all();
        box_mode = 1;
        press(Qt::Key_Delete);
        w->edits()->flush();
        why("gone", count_named({kPhotoA, kPhotoB, kPhotoC}) == 0 && cat().size() == 1 && w->source().photos.empty());
        why("files_stay", tree_of(dest_n(1)) == dest_before);
        why("row_zero", row_text("import") == previous_row(0));
        press(Qt::CTRL | Qt::Key_Z);
        why("undo", count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && w->source().photos.size() == 3 && row_text("import") == previous_row(3));
        press(Qt::CTRL | Qt::Key_Y);
        why("redo", count_named({kPhotoA, kPhotoB, kPhotoC}) == 0 && row_text("import") == previous_row(0) && tree_of(dest_n(1)) == dest_before);
        why("card", card_same());
        check("remove_and_reimport", why.s.empty(), why.s);
    }

    // ---- reimport
    {
        Why why;
        const Tree dest_before = tree_of(dest_n(1));
        const auto journal0 = journal_now();
        bool states = false, no_new = false, once = false, starts = false;
        std::optional<ImportResult> r;
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            d.set_mode(ImportMode::Copy);
            d.set_destination(dest_n(1));
            reading(d);
            starts = std::ranges::all_of(photos_asked, [&](const fs::path& p) { return p == parent; });   // after an import too: never the last source
            states = first_item_state(d, ItemState::InDestination);
            no_new = has(d.summary(), qtr(Str::ImportSumDestination).arg(3).toStdWString()) && !has(d.summary(), L" to import");
            go(d, dest_n(1));
            r = d.result();
            once = true;
        });
        why("states", states && no_new);
        why("ran", once && r && r->copied == 0 && r->reused == 3 && r->ready.size() == 3);
        why("start_folder", starts);
        why("no_dash2", names_in(dest_n(1)) == abc_names && tree_of(dest_n(1)) == dest_before);
        why("back", count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && journal_now() == journal0);
        why("line", w->status() == done_text(3, 0, 3));
        // once more: all in the catalog
        bool in_cat = false, off = false;
        std::wstring problem;
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            d.set_mode(ImportMode::Copy);
            d.set_destination(dest_n(1));
            reading(d);
            in_cat = first_item_state(d, ItemState::InCatalog);
            problem = d.problem();
            const auto* b = d.findChild<QPushButton*>(QStringLiteral("import_start"));
            off = b && !b->isEnabled();
        });
        why("all_in_catalog", in_cat && off && problem == std::wstring(tr(Str::ImportNothing, language())));
        why("card", card_same());
        check("reimport", why.s.empty(), why.s);
    }

    // ---- filter_reset
    {
        Why why;
        remove_previous(why);
        PhotoFilter picked;
        picked.flags = {Flag::Pick};
        w->set_filter(picked);
        why("filter_on", w->filter().any());
        run_import({ca, cb, cc}, [&](ImportDialog& d) { go(d, dest_n(1)); });
        why("empty_after", w->source_key() == kImportSourceKey && !w->filter().any() && w->source().photos.size() == 3);
        // Lock Filter on: the locked filter stays
        remove_previous(why);
        w->set_filter_lock(true);
        w->set_filter(picked);
        run_import({ca, cb, cc}, [&](ImportDialog& d) { go(d, dest_n(1)); });
        why("locked_kept", w->source_key() == kImportSourceKey && w->filter() == picked);
        w->set_filter(PhotoFilter{});
        w->set_filter_lock(false);
        why("clean", !w->filter().any() && w->source().photos.size() == 3);
        why("card", card_same());
        check("filter_reset", why.s.empty(), why.s);
    }

    // ---- collision
    {
        Why why;
        remove_previous(why);
        std::error_code ec;
        fs::create_directories(dest_n(2), ec);
        const std::string old_bytes = "not the photo: a file of A's name that was here first";
        {
            std::ofstream out(dest_n(2) / kPhotoA, std::ios::binary);
            out << old_bytes;
        }
        const size_t boxes0 = boxes.size();
        const auto journal0 = journal_now();
        std::optional<ImportResult> r;
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            go(d, dest_n(2), Organize::OneFolder);
            r = d.result();
        });
        const std::string dash2 = std::string(fs::path(kPhotoA).stem().string()) + "-2" + fs::path(kPhotoA).extension().string();
        why("ran", r && r->copied == 3 && r->renamed.size() == 1);
        why("dash2", fs::exists(dest_n(2) / dash2, ec) && bytes_of(dest_n(2) / dash2) == bytes_of(ca));
        why("old_kept", bytes_of(dest_n(2) / kPhotoA) == old_bytes);
        why("catalog", cat().size() == 4 && in_catalog_named(dash2.c_str()) && !in_catalog_named(kPhotoA));
        why("box", boxes.size() == boxes0 + 1 && boxes.back().icon == QMessageBox::Information &&
                       has(boxes.back().text, qtr(Str::ImportRenamed).arg(QString::fromStdString(kPhotoA), QString::fromStdString(dash2)).toStdWString()));
        why("journal", journal_now() == journal0);
        why("card", card_same());
        check("collision", why.s.empty(), why.s);
    }

    // ---- stop_message
    {
        Why why;
        remove_previous(why);
        const size_t boxes0 = boxes.size();
        const auto journal0 = journal_now();
        fs::path first_file;
        std::optional<ImportResult> r;
        auto reads = std::make_shared<std::atomic<int>>(0);
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            d.test_hooks.fault = [reads](bool write, uint64_t at) { return !write && at == 0 && ++*reads == 2 ? 1167u : 0u; };   // the second photo's first read: the card is gone
            d.set_mode(ImportMode::Copy);
            d.set_organize(Organize::ByDate);
            d.set_destination(dest_n(3));
            reading(d);
            if (!d.items().empty()) first_file = d.items().front().src.path;
            d.start();
            if (d.running()) pump_until([&] { return d.result().has_value(); }, soon());
            r = d.result();
        });
        why("stopped", r && r->stop == ImportStop::SourceGone && r->copied == 1 && r->not_done == 2 && r->ready.size() == 1);
        why("box", boxes.size() == boxes0 + 1 && boxes.back().icon == QMessageBox::Warning &&
                       has(boxes.back().text, std::wstring(tr(Str::ImportStoppedGone, language()))) &&
                       has(boxes.back().text, qtr(Str::ImportNotCopied).arg(2).toStdWString()));
        why("first_only", cat().size() == 2 && !first_file.empty() && in_catalog_named(first_file.filename().string().c_str()) && count_named({kPhotoA, kPhotoB, kPhotoC}) == 1);
        why("no_temp", temp_files_in(dest_n(3)) == 0 && names_in(dest_n(3)).size() == 1);
        why("journal", journal_now() == journal0);
        why("card", card_same());
        check("stop_message", why.s.empty(), why.s);
    }

    // ---- cancel
    {
        Why why;
        remove_previous(why);
        const size_t boxes0 = boxes.size();
        const auto journal0 = journal_now();
        std::optional<ImportResult> r;
        auto files = std::make_shared<std::atomic<int>>(0);
        auto last = std::make_shared<std::atomic<uint64_t>>(UINT64_MAX);
        auto hold = std::make_shared<std::atomic<bool>>(false);
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            d.test_hooks.on_chunk = [files, last, hold](uint64_t bytes) {   // `bytes` counts up inside a photo: a value that does not rise is the first chunk of the next photo
                if (bytes <= last->exchange(bytes) && ++*files == 2) {   // the first chunk of the second photo: wait there for the cancel
                    hold->store(true);
                    for (int i = 0; i < 20000 && hold->load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                return true;
            };
            d.set_mode(ImportMode::Copy);
            d.set_organize(Organize::ByDate);
            d.set_destination(dest_n(4));
            reading(d);
            d.start();
            if (d.running()) pump_until([&] { return hold->load(); }, soon());
            d.cancel();
            hold->store(false);
            if (d.running()) pump_until([&] { return d.result().has_value(); }, soon());
            r = d.result();
        });
        why("cancelled", r && r->stop == ImportStop::Cancelled && r->copied == 1 && r->not_done == 2 && r->ready.size() == 1);
        why("line", w->status().find(std::wstring(tr(Str::ImportCancelled, language()))) != std::wstring::npos);
        why("finished_only", cat().size() == 2 && count_named({kPhotoA, kPhotoB, kPhotoC}) == 1);
        why("no_temp", temp_files_in(dest_n(4)) == 0 && names_in(dest_n(4)).size() == 1);
        why("no_box", boxes.size() == boxes0);
        why("journal", journal_now() == journal0);
        why("card", card_same());
        {   // a cancelled import that also has a failure: the box says "cancelled" at the top, as it does for a stop (made up result, no photos)
            ImportResult c;
            c.stop = ImportStop::Cancelled;
            c.not_done = 2;
            c.failed.push_back({L"E:\\DCIM\\100MSDCF\\DSC01234.ARW", qtr(Str::ImportReadFailed).arg(QStringLiteral("x")).toStdWString()});
            w->finish_import(c, w->import_options());
            why("cancel_box", boxes.size() == boxes0 + 1 && boxes.back().text.starts_with(std::wstring(tr(Str::ImportCancelled, language()))) &&
                                  has(boxes.back().text, qtr(Str::ImportNotCopied).arg(2).toStdWString()));
        }
        check("cancel", why.s.empty(), why.s);
    }

    // ---- add_mode
    {
        Why why;
        remove_previous(why);
        std::map<int, Tree> dests;
        for (int i = 1; i <= 4; ++i) dests[i] = tree_of(dest_n(i));
        const auto journal0 = journal_now();
        folder_answer = card;
        std::optional<ImportResult> r;
        run_import({}, [&](ImportDialog& d) {
            if (auto* b = d.findChild<QPushButton*>(QStringLiteral("import_choose_folder"))) b->click();
            reading(d);
            d.set_mode(ImportMode::Add);
            reading(d);
            d.start();
            if (d.running()) pump_until([&] { return d.result().has_value(); }, soon());
            r = d.result();
        });
        folder_answer.reset();
        bool untouched = true;
        for (int i = 1; i <= 4; ++i) untouched = untouched && tree_of(dest_n(i)) == dests[i];
        why("ran", r && r->copied == 0 && r->ready.size() == 3);
        why("no_copy", untouched);
        why("card_paths", count_named({kPhotoA, kPhotoB, kPhotoC}) == 3 && std::count_if(cat().begin(), cat().end(), [&](const PhotoRef& p) { return p.path.parent_path() == card_dir; }) == 3);
        why("journal", journal_now() == journal0);
        why("mode", load_app_config(app_json).import.mode == ImportMode::Add);
        why("card", card_same());
        remove_previous(why);
        why("cleaned", count_named({kPhotoA, kPhotoB, kPhotoC}) == 0);
        check("add_mode", why.s.empty(), why.s);
    }

    // ---- korean
    {
        Why why;
        w->set_ui_language(Lang::Ko);
        std::wstring title;
        run_import({ca, cb, cc}, [&](ImportDialog& d) {
            title = d.windowTitle().toStdWString();
            go(d, dest_n(1));
        });
        why("title", title == L"사진 가져오기");
        why("line", has(w->status(), L"가져옴") && has(w->status(), L"이미 대상에 있음 3)") && w->status() == done_text(3, 0, 3));
        why("row", row_text("import") == previous_row(3) && has(*row_text("import"), L"지난 가져오기"));
        w->set_ui_language(Lang::En);
        why("card", card_same());
        check("korean", why.s.empty(), why.s);
    }

    // ---- menu_off and the confirm page's Cancel
    {
        Why why;
        const std::string config0 = config_text();
        const auto journal0 = journal_now();
        const size_t cat0 = cat().size();
        const Tree dest_before = tree_of(dest_n(1));
        const std::string last0 = bytes_of(last_import_file());
        run_import({ca}, [&](ImportDialog& d) { d.reject(); });
        why("cancel", config_text() == config0 && journal_now() == journal0 && cat().size() == cat0 && tree_of(dest_n(1)) == dest_before && bytes_of(last_import_file()) == last0);
        why("cancel_card", card_same());
        MainWindow bare(/*activate=*/false);
        why("menu_off", !bare.action(Act::Import)->isEnabled() && w->action(Act::Import)->isEnabled());
        check("menu_off", why.s.empty(), why.s);
    }

    // ---- previous_row: only the last import, back after a restart, a newer file
    {
        Why why;
        remove_previous(why);
        run_import({ca}, [&](ImportDialog& d) { go(d, dest_n(5)); });
        run_import({cb, cc}, [&](ImportDialog& d) { go(d, dest_n(5)); });
        why("last_only", w->source_key() == kImportSourceKey && w->source().photos.size() == 2 && row_text("import") == previous_row(2));
        const auto in_source_named = [&](const char* name) {
            return std::any_of(w->source().photos.begin(), w->source().photos.end(), [&](const PhotoRef& p) { return p.path.filename() == fs::path(name); });
        };
        why("not_first", !in_source_named(kPhotoA) && in_source_named(kPhotoB) && in_source_named(kPhotoC) && count_named({kPhotoA}) == 1);
        w->collection_list()->on_apply("all");
        settle(100);
        why("all", w->source_key() == kCatalogSourceKey);
        w->collection_list()->on_apply("import");
        settle(100);
        why("back", w->source_key() == kImportSourceKey && w->source().photos.size() == 2);
        why("close1", close());
        if (const std::string up = start(a, false); !up.empty()) {
            check("previous_row", false, up);
        } else {
            why("restart_row", row_text("import") == previous_row(2));
            w->collection_list()->on_apply("import");
            settle(100);
            why("restart_photos", w->source_key() == kImportSourceKey && w->source().photos.size() == 2);
            why("close2", close());
            const fs::path file = a / L"library" / L"last_import.json";
            const std::string newer = R"({"version":2,"photos":["x"]})";
            {
                std::ofstream out(file, std::ios::binary);
                out << newer;
            }
            if (const std::string up2 = start(a, false); !up2.empty()) {
                check("previous_row", false, up2);
            } else {
                why("v2_no_row", !row_text("import").has_value());
                why("v2_bytes", bytes_of(file) == newer);
                why("card", card_same());
                check("previous_row", why.s.empty(), why.s);
            }
        }
    }
    {
        const bool closed = w ? close() : true;
        const bool user = config_stamp() == stamp_before;
        const bool cc0_same = listing(cc0) == cc0_before;
        check("config", closed && user && cc0_same && errors == 0, std::format("closed={},user={},cc0={},load_errors={}", closed, user, cc0_same, errors));
    }
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
